import {mountEditor} from './editor.js';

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

const presets = {
  workshop:{url:'/examples/workshop.json',title:'Производственный цех'},
  site:{url:'/example.json',title:'Строительная площадка'},
};
const savedKey='rosl.planner.scenario.v2';
let scenario, scenarioTitle, result, objective = 'profit', ledgerRows = 30;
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
  const interval = Math.ceil(horizon / 7);
  const ticks = [];
  for (let step=0; step<horizon; step+=interval) ticks.push(step);
  if (horizon-ticks.at(-1)<interval/2 && ticks.length>1) ticks.pop();
  ticks.push(horizon);
  for (const step of ticks) {
    const marker = create('span',fmt(step));
    marker.style.left=100*step/horizon+'%';
    scale.append(marker);
  }
  axis.append(create('span','Исполнитель / шаг'), scale);
  element.append(axis);
  for (const resource of scenario.executors) {
    const orders = plan.orders.filter(order => order.executor === resource.id);
    const row = create('div', undefined, 'schedule-row');
    const label = create('span', resource.id, 'schedule-name');
    label.append(create('small', 'Работ · '+fmt(orders.length)));
    const track = create('div', undefined, 'track');
    track.style.setProperty('--step', 100 / Math.min(horizon, 28) + '%');
    const place = (bar,start,end) => {
      bar.style.setProperty('--start', 100 * start / horizon + '%');
      bar.style.setProperty('--length', 100 * (end - start) / horizon + '%');
      track.append(bar);
    };
    for (const [start,end] of resource.unavailable??[]) {
      if (start>=horizon) continue;
      const bar = create('span',undefined,'task absence');
      bar.title = 'Недоступен · шаги '+fmt(start)+'–'+fmt(end);
      place(bar,start,Math.min(end,horizon));
    }
    for (const order of orders) {
      const task = create('span', order.id, order.on_time ? 'task' : 'task late');
      const labelText = order.id+' · шаги '+fmt(order.start)+'–'+fmt(order.end);
      task.setAttribute('role','img');
      task.setAttribute('aria-label', labelText);
      task.title = labelText;
      place(task,order.start,order.end);
    }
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
  $('scenario-name').textContent = scenarioTitle;
  $('scenario-summary').textContent = fmt(result.horizon)+' шагов · '+fmt(scenario.orders.length)+' заказов · '+
    fmt(scenario.executors.length)+' исполнителей';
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

async function calculate(draft,title) {
  const oldStatus = $('status').textContent;
  $('calculate').disabled = true;
  $('status').textContent = 'Рассчитываем планы…';
  try {
    result = await request('/api/solve',{
      method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(draft),
    });
    scenario = draft;
    scenarioTitle = title;
    try {localStorage.setItem(savedKey,JSON.stringify({scenario,title}));} catch {}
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
async function loadPreset(id) {
  const preset = presets[id];
  return {scenario:await request(preset.url),title:preset.title};
}
const editor = mountEditor({
  calculate,loadPreset,
  back:()=>{if(currentPlan()?.metrics) showCash(currentPlan());},
  openJson:draft=>{
    $('scenario-json').value = JSON.stringify(draft,null,2);
    showError('scenario-error','');
    $('scenario-dialog').showModal();
  },
});
$('edit').onclick = () => editor.open(scenario ?? fallback.scenario,scenarioTitle ?? fallback.title);
$('close').onclick = () => $('scenario-dialog').close();
$('example').onclick = () => {$('scenario-json').value = JSON.stringify(fallback.scenario,null,2);};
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
    draft = draft?.scenario && Array.isArray(draft.plans) ? draft.scenario : draft;
    $('calculate').disabled = true;
    try {
      await request('/api/validate',{
        method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(draft),
      });
    } finally {
      $('calculate').disabled = false;
    }
    $('scenario-dialog').close();
    editor.open(draft,'Сценарий из JSON');
    showError('error','');
  } catch (error) {
    showError('scenario-error',error.message);
  }
};
$('print-plan').onclick=()=>window.print();
$('download').onclick = () => {
  const file = new Blob([JSON.stringify({title:scenarioTitle,scenario,...result},null,2)],{type:'application/json'});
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

let fallback;
(async () => {
  try {
    fallback = await loadPreset('workshop');
    $('edit').disabled = false;
    let saved;
    try {saved=JSON.parse(localStorage.getItem(savedKey));} catch {}
    if (saved?.scenario && typeof saved.title==='string') {
      try {
        await calculate(saved.scenario,saved.title);
        return;
      } catch {
        try {localStorage.removeItem(savedKey);} catch {}
      }
    }
    await calculate(fallback.scenario,fallback.title);
  } catch (error) {
    showError('error',error.message);
    $('status').textContent = 'Расчёт недоступен';
  }
})();
