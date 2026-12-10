const $ = id => document.getElementById(id);
const number = new Intl.NumberFormat('ru-RU');
const fmt = value => value == null ? '—' : number.format(value);
const names = {profit:'Прибыль', revenue:'Выручка', rating:'Рейтинг'};
const statuses = {
  OPTIMAL:'Оптимум доказан',
  FEASIBLE:'Допустимый план',
  INFEASIBLE:'Допустимого плана нет',
  UNKNOWN:'Поиск не успел завершиться',
};

let example, scenario, result, objective = 'profit', ledgerRows = 30;
let cashPoints = [];
const objectives = [...document.querySelectorAll('[data-objective]')];

function create(tag, text, className) {
  const node = document.createElement(tag);
  if (text !== undefined) node.textContent = text;
  if (className) node.className = className;
  return node;
}

function table(target, headers, rows, activeRow = -1) {
  const element = create('table');
  const head = element.createTHead().insertRow();
  for (const header of headers) {
    const cell = create('th', header);
    cell.scope = 'col';
    head.append(cell);
  }
  const body = element.createTBody();
  rows.forEach((values, index) => {
    const row = body.insertRow();
    if (index === activeRow) row.className = 'active';
    for (const value of values) row.insertCell().textContent = value;
  });
  target.replaceChildren(element);
}

function showError(id, message) {
  $(id).textContent = message;
  $(id).hidden = !message;
}

function currentPlan() {
  return result?.plans.find(plan => plan.objective === objective);
}

function showSchedule(plan) {
  const element = $('schedule');
  element.replaceChildren();
  if (!plan.orders.length) {
    element.append(create('p', 'В плане нет работ.', 'empty'));
    return;
  }
  const horizon = result.horizon;
  const axis = create('div', undefined, 'schedule-axis');
  const scale = create('div', undefined, 'scale');
  const ticks = Math.min(7, horizon);
  for (let i = 0; i <= ticks; i += 1) scale.append(create('span', fmt(Math.floor(i * horizon / ticks))));
  axis.append(create('span','Шаг'), scale);
  element.append(axis);
  for (const order of plan.orders) {
    const row = create('div', undefined, 'schedule-row');
    const label = create('span', order.id, 'schedule-name');
    label.append(create('small', order.executor));
    const track = create('div', undefined, 'track');
    track.style.setProperty('--step', 100 / Math.min(horizon, 28) + '%');
    const task = create('span', undefined, order.on_time ? 'task' : 'task late');
    const labelText = 'Шаги ' + fmt(order.start) + '–' + fmt(order.end);
    task.setAttribute('role','img');
    task.setAttribute('aria-label', labelText);
    task.title = labelText;
    task.style.setProperty('--start', 100 * order.start / horizon + '%');
    task.style.setProperty('--length', 100 * (order.end - order.start) / horizon + '%');
    track.append(task);
    row.append(label,track);
    element.append(row);
  }
}

function showCash(plan) {
  const canvas = $('cash-chart');
  const context = canvas.getContext('2d');
  const bounds = canvas.getBoundingClientRect();
  if (!bounds.width || !bounds.height) return;
  const dpr = Math.min(window.devicePixelRatio || 1, 2);
  canvas.width = bounds.width * dpr;
  canvas.height = bounds.height * dpr;
  context.scale(dpr,dpr);
  const values = plan.timeline.map(row => row.cash);
  const minimum = values.reduce((a,b) => Math.min(a,b));
  const maximum = values.reduce((a,b) => Math.max(a,b));
  const low = Math.min(minimum,0);
  const high = Math.max(maximum,1);
  const left = 64, right = bounds.width-12, top = 14, bottom = bounds.height-22;
  const y = value => bottom - (value-low)/(high-low)*(bottom-top);
  const x = index => left + index / Math.max(values.length-1,1)*(right-left);
  context.font = '11px Manrope, sans-serif';
  context.fillStyle = '#546c6f';
  context.textAlign = 'right';
  const ticks = [high, Math.round((high+low)/2), low];
  for (const value of new Set(ticks)) {
    const pos = y(value);
    context.fillText(fmt(value),left-9,pos+3);
    context.strokeStyle = '#e4eeea';
    context.beginPath();
    context.moveTo(left,pos);
    context.lineTo(right,pos);
    context.stroke();
  }
  cashPoints = values.map((value,index) => ({x:x(index), y:y(value)}));
  const drawLine = () => {
    context.beginPath();
    cashPoints.forEach((point,index) => index ? context.lineTo(point.x,point.y) : context.moveTo(point.x,point.y));
  };
  drawLine();
  context.lineTo(right,y(0));
  context.lineTo(left,y(0));
  context.closePath();
  const fill = context.createLinearGradient(0,top,0,bottom);
  fill.addColorStop(0,'#83c3ac99');
  fill.addColorStop(1,'#e1f3eb55');
  context.fillStyle = fill;
  context.fill();
  drawLine();
  context.strokeStyle = '#267267';
  context.lineWidth = 2.5;
  context.stroke();
  context.fillStyle = '#546c6f';
  context.textAlign = 'left';
  context.fillText('Шаг 0',left,bounds.height-4);
  context.textAlign = 'right';
  context.fillText('Шаг '+fmt(result.horizon),right,bounds.height-4);
  canvas.setAttribute('aria-label','Остаток денег. Минимум '+fmt(minimum)+', итог '+fmt(values.at(-1)));
  $('cash-caption').textContent = 'Итог '+fmt(values.at(-1));
}

function showLedger(plan) {
  const movingStock = row => Object.entries(row.materials)
    .map(([material, value]) => material + ' ' + fmt(value.stock) +
      (value.received || value.used ? ' (+' + fmt(value.received) + ', −' + fmt(value.used) + ')' : ''))
    .join(' · ');
  table($('ledger'),['Шаг','Поступления','Закупки','Проценты','Остаток денег','Остаток материалов'],
    plan.timeline.slice(0,ledgerRows).map(row => [
      fmt(row.day),fmt(row.prepayments+row.settlements),fmt(row.purchase_cost),
      fmt(row.interest),fmt(row.cash),movingStock(row) || '—',
    ]));
  $('more').hidden = plan.timeline.length <= ledgerRows;
}

function render() {
  const plan = currentPlan();
  $('workspace').hidden = false;
  $('status').textContent = statuses[plan.status];
  $('plan-content').hidden = !plan.metrics;
  $('plan-message').hidden = !!plan.metrics;
  $('plan-message').textContent = statuses[plan.status] + '. Проверьте ограничения сценария или выберите другую цель.';
  objectives.forEach(button => button.setAttribute('aria-pressed',String(button.dataset.objective===objective)));
  for (const card of document.querySelectorAll('[data-metric]')) card.classList.toggle('active',card.dataset.metric===objective);
  if (!plan.metrics) return;
  for (const metric of Object.keys(names)) $(metric).textContent = fmt(plan.metrics[metric]);
  $('completed').textContent = fmt(plan.orders.length) + ' / ' + fmt(plan.orders.length+plan.deferred_orders.length);
  $('deferred').textContent = plan.deferred_orders.length
    ? 'Отложено: ' + plan.deferred_orders.join(', ') : 'Все заказы запланированы';
  showSchedule(plan);
  showCash(plan);
  if (plan.purchases.length) {
    table($('purchases'),['Материал','Заказ','Приход','Объём','Стоимость'],
      plan.purchases.map(row => [row.material,fmt(row.order_day),fmt(row.arrival_day),fmt(row.quantity),fmt(row.cost)]));
  } else {
    $('purchases').replaceChildren(create('p','Покупки материалов не требуются.','empty'));
  }
  table($('comparison'),['Цель','Прибыль','Выручка','Рейтинг'],
    result.plans.map(row => [names[row.objective],fmt(row.metrics?.profit),fmt(row.metrics?.revenue),fmt(row.metrics?.rating)]),
    result.plans.indexOf(plan));
  showLedger(plan);
}

async function request(path, options) {
  const response = await fetch(path,options);
  const data = await response.json();
  if (!response.ok) throw new Error(data.error);
  return data;
}

async function calculate(draft) {
  const oldStatus = $('status').textContent;
  $('calculate').disabled = true;
  $('status').textContent = 'Рассчитываем планы…';
  try {
    result = await request('/api/solve',{
      method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(draft),
    });
    scenario = draft;
    ledgerRows = 30;
    $('download').disabled = false;
    render();
  } catch (error) {
    $('status').textContent = result ? oldStatus : 'Расчёт недоступен';
    throw error;
  } finally {
    $('calculate').disabled = false;
  }
}

for (const button of objectives) {
  button.onclick = () => {
    objective = button.dataset.objective;
    ledgerRows = 30;
    render();
  };
}
$('more').onclick = () => {ledgerRows += 30;showLedger(currentPlan());};
$('edit').onclick = () => {
  $('scenario-json').value = JSON.stringify(scenario ?? example,null,2);
  showError('scenario-error','');
  $('scenario-dialog').showModal();
};
$('close').onclick = () => $('scenario-dialog').close();
$('example').onclick = () => {$('scenario-json').value = JSON.stringify(example,null,2);};
$('scenario-file').onchange = async event => {
  const file = event.target.files[0];
  if (!file) return;
  try {
    if (file.size > 512*1024) throw new Error('Файл должен быть меньше 512 КБ');
    $('scenario-json').value = await file.text();
    showError('scenario-error','');
  } catch (error) {
    showError('scenario-error',error.message);
  } finally {
    event.target.value = '';
  }
};
$('scenario-form').onsubmit = async event => {
  event.preventDefault();
  showError('scenario-error','');
  try {
    let draft;
    try {
      draft = JSON.parse($('scenario-json').value);
    } catch {
      throw new Error('Исправьте синтаксис JSON.');
    }
    await calculate(draft);
    $('scenario-dialog').close();
    showError('error','');
  } catch (error) {
    showError('scenario-error',error.message);
  }
};
$('download').onclick = () => {
  const file = new Blob([JSON.stringify({scenario,...result},null,2)],{type:'application/json'});
  const url = URL.createObjectURL(file);
  const link = create('a');
  link.href = url;
  link.download = 'rosl-plan.json';
  link.click();
  setTimeout(() => URL.revokeObjectURL(url),2000);
};
$('cash-chart').onpointermove = event => {
  if (!cashPoints.length || !currentPlan()?.metrics) return;
  const first = cashPoints[0].x;
  const last = cashPoints.at(-1).x;
  const position = (event.offsetX-first)/Math.max(last-first,1);
  const index = Math.max(0,Math.min(cashPoints.length-1,Math.round(position*(cashPoints.length-1))));
  const entry = currentPlan().timeline[index];
  $('cash-caption').textContent = 'Шаг '+fmt(entry.day)+' · '+fmt(entry.cash);
};
$('cash-chart').onpointerleave = () => {
  if (currentPlan()?.metrics) $('cash-caption').textContent = 'Итог '+fmt(currentPlan().timeline.at(-1).cash);
};
new ResizeObserver(() => {
  const plan = currentPlan();
  if (plan?.metrics) showCash(plan);
}).observe($('cash-chart'));

(async () => {
  try {
    example = await request('/example.json');
    $('edit').disabled = false;
    await calculate(example);
  } catch (error) {
    showError('error',error.message);
    $('status').textContent = 'Расчёт недоступен';
  }
})();
