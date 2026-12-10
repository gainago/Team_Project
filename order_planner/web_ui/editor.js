const $ = id => document.getElementById(id);
const tabs = [...document.querySelectorAll('[data-editor-tab]')];

function node(tag, className = '', text) {
  const item = document.createElement(tag);
  item.className = className;
  if (text !== undefined) item.textContent = text;
  return item;
}

function action(text, handle, className = 'button button-light') {
  const button = node('button',className,text);
  button.type = 'button';
  button.onclick = handle;
  return button;
}

function numberField(label, item, key, {minimum=0, optional=false, placeholder}={}) {
  const field = node('label','editor-field',label);
  const input = node('input');
  input.type = 'number';
  input.step = '1';
  if (minimum !== null) input.min = String(minimum);
  input.value = item[key] ?? '';
  input.required = !optional;
  if (placeholder !== undefined) input.placeholder = String(placeholder);
  input.oninput = () => {
    if (input.value === '') delete item[key];
    else item[key] = input.valueAsNumber;
  };
  field.append(input);
  return field;
}

function check(label, checked, onChange) {
  const field = node('label','editor-check');
  const input = node('input');
  input.type = 'checkbox';
  input.checked = checked;
  input.onchange = () => onChange(input.checked);
  field.append(input,node('span','',label));
  return field;
}

function grid(...items) {
  const element = node('div','editor-grid');
  element.append(...items);
  return element;
}

function group(title, ...children) {
  const element = node('section','editor-group');
  element.append(node('h3','',title),...children);
  return element;
}

function replaceKey(object, previous, next) {
  return Object.fromEntries(Object.entries(object).map(([key,value]) => [key===previous?next:key,value]));
}

export function mountEditor({calculate, back, openJson, loadPreset}) {
  let draft, title = '', tab = 'budget';
  const form = $('structured-form');
  const content = $('editor-content');

  function message(text) {
    $('editor-error').textContent = text;
    $('editor-error').hidden = !text;
  }

  function summary() {
    $('editor-summary').textContent = title + ' · ' + draft.orders.length + ' заказов · ' +
      draft.executors.length + ' исполнителей · ' + draft.materials.length + ' материалов';
  }

  function unique(type, label) {
    let n=1;
    while (draft[type].some(item=>item.id===label+' '+n)) n+=1;
    return label+' '+n;
  }

  function renameField(label, type, item, heading) {
    const field = node('label','editor-field',label);
    const input = node('input');
    input.type = 'text';
    input.value = item.id;
    input.required = true;
    input.oninput = () => input.setCustomValidity('');
    input.onchange = () => {
      const current = item.id, next = input.value.trim();
      if (!next || draft[type].some(other=>other!==item&&other.id===next)) {
        input.setCustomValidity('Имя должно быть непустым и уникальным');
        input.reportValidity();
        return;
      }
      item.id = next;
      input.value = next;
      heading.textContent = next;
      for (const order of draft.orders) {
        if (type==='executors' && order.executors)
          order.executors=order.executors.map(value=>value===current?next:value);
        if (type==='materials' && order.materials)
          order.materials=replaceKey(order.materials,current,next);
      }
    };
    field.append(input);
    return field;
  }

  function record(type,item,label) {
    const element = node('article','editor-record');
    const heading = node('h3','',item.id);
    const header = node('header','editor-record-header');
    header.append(heading,action('Удалить',()=>{
      const inUse = draft.orders.some(order =>
        type==='executors' && order.executors?.includes(item.id) ||
        type==='materials' && Object.hasOwn(order.materials??{},item.id));
      if (inUse) {
        message('Сначала уберите ссылку на «'+item.id+'» из заказов.');
        return;
      }
      draft[type] = draft[type].filter(value=>value!==item);
      render();
    },'text-action'));
    element.append(header,renameField(label,type,item,heading));
    return element;
  }

  function add(text, handle) {
    return action(text,()=>{
      if (!form.reportValidity()) return;
      handle();
      render();
      content.querySelector('.editor-record:last-of-type input')?.focus({preventScroll:true});
    });
  }

  function budget() {
    draft.credit ??= {limit:0, interest_bps:0};
    const credit = draft.credit;
    const hint = node('p','editor-hint',
      'Один шаг соответствует единице времени сценария. Лимит ноль означает работу без овердрафта.');
    content.append(hint,grid(
      numberField('Горизонт, шаги',draft,'horizon',{minimum:1}),
      numberField('Начальный баланс',draft,'initial_cash'),
      numberField('Лимит овердрафта',credit,'limit',{optional:true,placeholder:0}),
      numberField('Процент за шаг, б. п.',credit,'interest_bps',{optional:true,placeholder:0}),
    ));
    content.append(node('p','editor-note','100 базисных пунктов равны 1%. Модель требует погасить долг к концу горизонта.'));
  }

  function executors() {
    for (const item of draft.executors) {
      const card = record('executors',item,'Имя исполнителя');
      item.unavailable ??= [];
      const slots = item.unavailable.map((slot,index)=>{
        const row = node('div','editor-nested');
        row.append(grid(numberField('Начало',slot,0),numberField('Конец',slot,1,{minimum:1})),
          action('Убрать интервал',()=>{
            item.unavailable.splice(index,1);
            render();
          },'text-action'));
        return row;
      });
      card.append(group('Недоступность',...slots,add('Добавить интервал',()=>{
        const start = item.unavailable.reduce((end,slot)=>Math.max(end,slot[1]),0);
        item.unavailable.push([start,start+1]);
      })));
      content.append(card);
    }
    content.append(add('Добавить исполнителя',()=>draft.executors.push({id:unique('executors','Исполнитель')})));
  }

  function materials() {
    for (const item of draft.materials) {
      const card = record('materials',item,'Название материала');
      item.batches ??= [];
      card.append(numberField('Начальный запас',item,'initial_stock',{optional:true,placeholder:0}));
      const packages = item.batches.map((batch,index)=>{
        const row = node('div','editor-nested');
        row.append(grid(numberField('Размер партии',batch,'size',{minimum:1}),numberField('Цена партии',batch,'cost'),
          numberField('Срок доставки',batch,'lead_time',{minimum:1})),
        action('Убрать партию',()=>{
          item.batches.splice(index,1);
          render();
        },'text-action'));
        return row;
      });
      card.append(group('Варианты поставок',...packages,add('Добавить партию',()=>item.batches.push({size:1,cost:0,lead_time:1}))));
      content.append(card);
    }
    content.append(add('Добавить материал',()=>draft.materials.push({id:unique('materials','Материал'),initial_stock:0,batches:[]})));
  }

  function orderMaterials(order) {
    if (!draft.materials.length)
      return group('Расход материалов',node('p','editor-hint','Добавьте материалы в соседнем разделе.'));
    const values = grid(...draft.materials.map(({id})=>{
      const amounts = {[id]:order.materials?.[id]??0};
      const field = numberField(id,amounts,id);
      field.lastChild.addEventListener('input',()=>{
        if (field.lastChild.value === '') return;
        const values = new Map(Object.entries(order.materials??{}));
        if (amounts[id] > 0) values.set(id,amounts[id]);
        else values.delete(id);
        order.materials = Object.fromEntries(values);
      });
      return field;
    }));
    return group('Расход материалов',values);
  }

  function scope(order) {
    const element = node('div','editor-checklist');
    const boxes = node('div','editor-checklist');
    const all = !Object.hasOwn(order,'executors');
    element.append(check('Любой исполнитель',all,checked=>{
      if (checked) delete order.executors;
      else order.executors = draft.executors.map(item=>item.id);
      update();
    }),boxes);
    function update() {
      const unrestricted = !Object.hasOwn(order,'executors');
      boxes.replaceChildren(...draft.executors.map(({id})=>{
        const row = check(id,unrestricted||order.executors.includes(id),checked=>{
          const selected = new Set(order.executors);
          if (checked) selected.add(id);
          else selected.delete(id);
          order.executors = [...selected];
        });
        row.firstChild.disabled = unrestricted;
        return row;
      }));
    }
    update();
    return group('Допуск к заказу',element);
  }

  function orders() {
    for (const item of draft.orders) {
      const card = record('orders',item,'Название заказа');
      card.append(grid(
        numberField('Старт возможен с',item,'release',{optional:true,placeholder:0}),
        numberField('Длительность',item,'duration',{minimum:1}),
        numberField('Срок',item,'deadline',{optional:true,placeholder:draft.horizon}),
        numberField('Стоимость заказа',item,'price'),
        numberField('Предоплата',item,'prepayment',{optional:true,placeholder:0}),
      ),check('Обязательный заказ',item.required??false,checked=>{ item.required=checked; }));
      const extra = node('details','editor-extra');
      extra.append(node('summary','','Уточнить сроки, рейтинг и допуск'),
        grid(
          numberField('Предельный срок',item,'latest_finish',{optional:true,placeholder:draft.horizon}),
          numberField('Премия за срочность',item,'rush_bonus',{optional:true,placeholder:0}),
          numberField('Срок для премии',item,'rush_deadline',{optional:true,placeholder:item.deadline??draft.horizon}),
          numberField('Баллы в срок',item,'rating_on_time',{optional:true,minimum:null,placeholder:1}),
          numberField('Баллы при задержке',item,'rating_late',{optional:true,minimum:null,placeholder:0}),
        ),scope(item));
      card.append(orderMaterials(item),extra);
      content.append(card);
    }
    content.append(add('Добавить заказ',()=>draft.orders.push({id:unique('orders','Заказ'),duration:1,price:0})));
  }

  function render() {
    summary();
    message('');
    content.replaceChildren();
    ({budget,executors,materials,orders})[tab]();
    for (const button of tabs) button.setAttribute('aria-pressed',String(button.dataset.editorTab===tab));
  }

  function open(value,label) {
    draft=structuredClone(value);
    title=label;
    tab='budget';
    $('planner-overview').hidden=true;
    $('editor-workspace').hidden=false;
    render();
  }

  function close() {
    $('editor-workspace').hidden=true;
    $('planner-overview').hidden=false;
    back();
  }

  tabs.forEach(button=>button.onclick=()=>{
    if (!form.reportValidity()) return;
    tab=button.dataset.editorTab;
    render();
  });
  document.querySelectorAll('[data-preset]').forEach(button=>button.onclick=async()=>{
    try {
      const preset=await loadPreset(button.dataset.preset);
      open(preset.scenario,preset.title);
    } catch (error) {
      message(error.message);
    }
  });
  $('back-overview').onclick=close;
  $('open-json').onclick=()=>{
    if (form.reportValidity()) openJson(structuredClone(draft));
  };
  form.onsubmit=async event=>{
    event.preventDefault();
    document.activeElement?.blur();
    if (!form.reportValidity()) return;
    message('');
    const button=$('editor-calculate');
    button.disabled=true;
    button.textContent='Рассчитываем…';
    try {
      await calculate(structuredClone(draft),title);
      close();
    } catch (error) {
      message(error.message);
    } finally {
      button.disabled=false;
      button.textContent='Рассчитать планы';
    }
  };
  return {open};
}
