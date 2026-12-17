import {icon,hydrateIcons} from './icons.js';
hydrateIcons();
const $=id=>document.getElementById(id),fmt=n=>n==null?'—':new Intl.NumberFormat('ru-RU',{maximumFractionDigits:0}).format(n),pct=n=>n==null?'—':`${(n*100).toFixed(1).replace('.',',')}%`;
const esc=s=>String(s??'').replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
const state={session:null,summary:null,view:'flow',observers:[],network:null,maps:{},layers:{},flow:null,route:null,quality:null,custom:null,draw:[],drawing:false,scenario:'weekday',filter:'all',observerLayer:false,basemap:'light',flowRequest:0,jobWasRunning:false,ready:false};
const areaNames={kashira:'Каширское шоссе',m4:'М-4 «Дон»',vidnoe:'Город Видное',razvilka:'Посёлок Развилка',airport:'Коридор Домодедово',all:'Весь полигон',custom:'Выбранная зона'};
const sourceNames=['Камеры','АЗС','Аэропорт','Магазины','Сотовая связь','Транспорт'];
const sourceTypes=['camera','fuel','airport','store','cell','transit'];
const sourceIcons=['camera','fuel','plane','shopping','cell','transit'];
const sourceColors=['#7395cf','#d2b16d','#a79bcf','#8fb99d','#9ab7c2','#d4ba9d'];
const kindNames={worker:'Работающий',student:'Учащийся',retired:'Пенсионер',courier:'Курьер'};
let hourlyChart,qualityChart,pollTimer,drawerFocus;
function toast(message,error=false){const t=document.createElement('div');t.className=`toast${error?' error':''}`;t.innerHTML=`${icon(error?'info':'check')}<span>${esc(message)}</span><button class="toast-close" aria-label="Закрыть">×</button>`;t.querySelector('button').onclick=()=>t.remove();$('toast-region').append(t);setTimeout(()=>t.remove(),error?10000:6500);}
function banner(message,error=false){$('global-status').hidden=!message;$('global-status').className=`status-banner${error?' error':''}`;$('global-status').innerHTML=message?`${icon(error?'info':'activity')}<span>${esc(message)}</span>`:'';}
async function api(path,body,options={}){const headers={};if(body!==undefined){headers['Content-Type']='application/json';if(state.session?.csrf)headers['X-CSRF-Token']=state.session.csrf;}const response=await fetch(`/api/v1${path}`,{method:body===undefined?'GET':'POST',headers,body:body===undefined?undefined:JSON.stringify(body),signal:options.signal});const data=await response.json();if(!response.ok){if(response.status===401&&path!='/session'&&path!='/login')banner('Сессия истекла. Выберите роль для повторного входа.',true);throw new Error(data.error||`Ошибка сервера: ${response.status}`);}return data;}
async function busy(button,fn){if(button.disabled)return;const html=button.innerHTML;button.disabled=true;button.setAttribute('aria-busy','true');button.innerHTML=`${icon('clock')} Расчёт…`;try{return await fn();}catch(e){toast(e.message,true);}finally{button.innerHTML=html;button.disabled=false;button.removeAttribute('aria-busy');}}
function download(name,content,type='text/csv;charset=utf-8'){const blob=new Blob([content],{type}),url=URL.createObjectURL(blob),a=document.createElement('a');a.href=url;a.download=name;a.click();setTimeout(()=>URL.revokeObjectURL(url),5000);}
function csv(rows){return '\uFEFF'+rows.map(row=>row.map(value=>`"${String(value??'').replaceAll('"','""')}"`).join(';')).join('\r\n');}
function moscowDate(iso){return new Intl.DateTimeFormat('en-CA',{timeZone:'Europe/Moscow',year:'numeric',month:'2-digit',day:'2-digit'}).format(new Date(iso));}
function moscowTime(iso){return new Intl.DateTimeFormat('ru-RU',{timeZone:'Europe/Moscow',hour:'2-digit',minute:'2-digit'}).format(new Date(iso));}
function timeRange(date,from,to){let endDate=date;if(to==='00:00'||to<=from){const dt=new Date(`${date}T12:00:00Z`);dt.setUTCDate(dt.getUTCDate()+1);endDate=dt.toISOString().slice(0,10);}return {from:`${date}T${from}:00+03:00`,to:`${endDate}T${to}:00+03:00`};}
function currentQuery(){if(!$('flow-date').value)throw new Error('Выберите дату исследования');const segment=$('area').value==='custom'?state.custom:{area:$('area').value};if(!segment)throw new Error('Выберите участок на карте');return {segment,...timeRange($('flow-date').value,$('time-from').value,$('time-to').value)};}
function createMap(id){if(state.maps[id])return state.maps[id];if(!window.L){banner('Библиотека карты не загрузилась. Проверьте локальные ресурсы.',true);return null;}const map=L.map(id,{zoomControl:false,preferCanvas:true,attributionControl:true}).setView([55.573,37.755],11);L.control.zoom({position:'bottomright'}).addTo(map);state.maps[id]=map;
  const tile=L.tileLayer('https://tile.openstreetmap.org/{z}/{x}/{y}.png',{maxZoom:19,attribution:'&copy; <a href="https://www.openstreetmap.org/copyright">OpenStreetMap</a>'}).addTo(map);state.layers[`${id}:tile`]=tile;
  let errors=0;tile.on('tileerror',()=>{if(++errors===12){const hint=id==='flow-map'?$('map-tip'):null;if(hint)hint.innerHTML=`${icon('info')} Подложка недоступна. Дорожный граф работает офлайн.`;map.getContainer().style.background='#e8eee8';}});
  map.getPane('tilePane').style.filter='saturate(.45)';new ResizeObserver(()=>map.invalidateSize({pan:false})).observe(map.getContainer());if(state.network)renderNetwork(id);if(id==='flow-map')map.on('click',onMapClick);if(id==='route-map'){
    map.on('click',pickManualPosition);
    map.createPane('routePaths').style.zIndex=420;
    state.routeRenderer=L.svg({pane:'routePaths'});
    if(state.ready)loadMetro();
  }
  return map;
}
function renderNetwork(id){const map=state.maps[id];if(!map||!state.network)return;state.layers[`${id}:roads`]?.remove();state.layers[`${id}:roads`]=L.geoJSON(state.network,{style:f=>({color:state.basemap==='dark'?'#647b82':'#b4bfb0',weight:['motorway','trunk'].includes(f.properties.road_class)?3:1.5,opacity:.65}),onEachFeature:(f,layer)=>{if(id==='flow-map')layer.on('click',e=>{if(state.drawing)return;L.DomEvent.stopPropagation(e);selectRoad(f);});}}).addTo(map);}
function clearLayer(key){state.layers[key]?.remove();delete state.layers[key];}
function fitMap(id){const map=state.maps[id];if(!map)return;const target=state.layers[`${id}:selected`]||state.layers[`${id}:route`]||state.layers[`${id}:roads`];if(target?.getBounds().isValid())map.fitBounds(target.getBounds(),{padding:[35,35],maxZoom:14});}
function selectRoad(feature){const ids=state.network.features.filter(f=>f.properties.name===feature.properties.name).map(f=>f.properties.edge_id);invalidateFlow();state.custom={edge_ids:ids};$('area').value='custom';$('map-area-label').textContent=feature.properties.name;$('map-tip').innerHTML=`${icon('map-pin')} ${esc(feature.properties.name)} · ${ids.length} рёбер`;renderSelected();toast(`Выбран участок: ${feature.properties.name}. Нажмите «Рассчитать поток».`);}
function featureInArea(f,area){const c=f.geometry.coordinates[0],[lon,lat]=c,n=f.properties.name,cls=f.properties.road_class;const km=(x,y)=>Math.hypot((lat-y)*111.2,(lon-x)*62.5);return area==='all'||area==='m4'&&(cls==='motorway'||n.includes('Дон'))||area==='kashira'&&n.includes('Кашир')||area==='vidnoe'&&km(37.709,55.553)<4||area==='razvilka'&&km(37.744,55.590)<2.7||area==='airport'&&km(37.858,55.451)<7;}
function renderSelected(){const map=state.maps['flow-map'];if(!map||!state.network)return;clearLayer('flow-map:selected');const area=$('area').value;let features;if(area==='custom'&&state.custom?.geometry){const geom=state.custom.geometry;state.layers['flow-map:selected']=L.geoJSON({type:'Feature',geometry:geom},{style:{color:'#6a95d3',weight:2,fillColor:'#94b5e0',fillOpacity:.15}}).addTo(map);return;}if(area==='custom'){const ids=new Set(state.custom?.edge_ids||[]);features=state.network.features.filter(f=>ids.has(f.properties.edge_id));}else features=state.network.features.filter(f=>featureInArea(f,area));const heat=new Map((state.flow?.heat||[]).map(x=>[x.edge_id,x.count]));const max=Math.max(1,...heat.values());state.layers['flow-map:selected']=L.geoJSON({type:'FeatureCollection',features},{style:f=>{const v=(heat.get(f.properties.edge_id)||0)/max;return{color:state.flow?v>.65?'#d77f4c':v>.3?'#d5b54c':v>.08?'#a7ba6c':'#8cab9d':'#9cb958',weight:state.flow?4:4.5,opacity:.9};},onEachFeature:(f,layer)=>layer.bindTooltip(`${esc(f.properties.name)}${heat.has(f.properties.edge_id)?` · ${fmt(heat.get(f.properties.edge_id))} наблюдённых`:''}`)}).addTo(map);}
function onMapClick(e){if(!state.drawing)return;state.draw.push([e.latlng.lng,e.latlng.lat]);renderDrawing();}
function renderDrawing(){clearLayer('flow-map:drawing');const points=state.draw.map(([x,y])=>[y,x]);const group=L.layerGroup();if(points.length>1)L.polyline(points,{color:'#729d57',dashArray:'5,5',weight:2}).addTo(group);points.forEach(p=>L.circleMarker(p,{radius:4,color:'#79a35a',fillOpacity:1,fillColor:'#d4f76b'}).addTo(group));group.addTo(state.maps['flow-map']);state.layers['flow-map:drawing']=group;$('draw-hint').textContent=`${points.length} точек · нужно минимум 3`;$('finish-draw').disabled=points.length<3;}
function stopDrawing(){state.drawing=false;state.draw=[];$('draw-actions').hidden=true;$('draw-polygon').setAttribute('aria-pressed','false');state.maps['flow-map'].getContainer().style.cursor='';clearLayer('flow-map:drawing');}
function observerIcon(type){const index=sourceTypes.indexOf(type);return L.divIcon({className:'',html:`<span class="observer-marker" style="background:${sourceColors[index]||'#8297b5'}">${icon(sourceIcons[index]||'radar')}</span>`,iconSize:[24,24],iconAnchor:[12,12]});}
function renderObservers(id='observer-map'){const map=state.maps[id];if(!map)return;clearLayer(`${id}:observers`);const group=L.layerGroup();const filtered=id==='flow-map'?state.observers.filter(o=>o.type==='camera'):filteredObservers();filtered.forEach(o=>{if(id==='observer-map'&&$('coverage-toggle').checked)L.circle([o.lat,o.lon],{radius:o.radius_m,color:sourceColors[sourceTypes.indexOf(o.type)],weight:1,fillOpacity:.08,opacity:.35}).addTo(group);L.marker([o.lat,o.lon],{icon:observerIcon(o.type)}).bindPopup(`<strong>${esc(o.name)}</strong>${esc(o.code)}<br>Вероятность регистрации: ${pct(o.p_detect)}<br>Погрешность: ${fmt(o.accuracy_m)} м`).on('click',()=>{if(id==='observer-map')showObserver(o);}).addTo(group);});group.addTo(map);state.layers[`${id}:observers`]=group;}
function filteredObservers(){const text=$('observer-search').value.toLowerCase();return state.observers.filter(o=>(state.filter==='all'||o.type===state.filter)&&`${o.name} ${o.code} ${o.owner}`.toLowerCase().includes(text));}
function renderObserverList(){const items=filteredObservers();$('observer-count').textContent=`${fmt(items.length)} наблюдателей в реестре`;$('observer-list').innerHTML=items.length?items.map(o=>`<button class="observer-card" data-observer="${o.id}"><span class="observer-type-icon" style="background:${sourceColors[sourceTypes.indexOf(o.type)]}20;color:${sourceColors[sourceTypes.indexOf(o.type)]}">${icon(sourceIcons[sourceTypes.indexOf(o.type)])}</span><span class="observer-card-copy"><strong>${esc(o.name)}</strong><small>${esc(o.code)} · ${esc(o.format)}</small></span>${icon('chevron')}</button>`).join(''):'<div class="timeline-empty">Источники не найдены. Измените фильтр или поисковый запрос.</div>';renderObservers();}
function showObserver(o){
  const index=sourceTypes.indexOf(o.type);
  const schedule=o.active_from&&o.active_to
    ?`<div><small>Период работы · МСК</small><strong>${manualDateTime.format(new Date(o.active_from))} – ${manualDateTime.format(new Date(o.active_to))}</strong></div>`:'';
  $('observer-detail').hidden=false;$('observer-detail').innerHTML=`<div class="panel-title">${icon(sourceIcons[index])}<h2>${esc(o.name)}</h2><span class="tag tag-green">${esc(o.code)}</span></div><div class="detail-grid"><div><small>Формат источника</small><strong>${esc(o.format)}</strong></div><div><small>Вероятность регистрации</small><strong>${pct(o.p_detect)}</strong></div><div><small>Погрешность положения</small><strong>${fmt(o.accuracy_m)} м</strong></div><div><small>Радиус покрытия</small><strong>${fmt(o.radius_m)} м</strong></div>${schedule}</div><div class="hierarchy">${o.hierarchy.map(s=>`<span>${esc(s)}</span>`).join(icon('chevron'))}</div>`;state.maps['observer-map'].setView([o.lat,o.lon],14);document.querySelectorAll('[data-observer]').forEach(el=>el.classList.toggle('selected',Number(el.dataset.observer)===o.id));}
function updateSummary(summary){const prior=state.summary?.fingerprint;state.summary=summary;state.ready=summary.ready;if(!summary.ready)return;if(prior!==summary.fingerprint){state.quality=null;renderQuality();}$('metric-observations').textContent=fmt(summary.observations);$('metric-observers').textContent=fmt(summary.observers);$('metric-agents').textContent=fmt(summary.agents);$('metric-seed').textContent=`агентов · ${summary.config.days} суток · seed ${summary.config.seed}`;$('metric-cameras').textContent=`${summary.config.cameras} камер + 5 других типов`;$('edge-count').textContent=`${fmt(summary.graph_edges)} рёбер · 4 партиции`;$('dataset-footer').textContent=`Локальная модель · seed ${summary.config.seed} · ${summary.config.days} суток · ${summary.generation_s.toFixed(1)} с`;
  const date=summary.config.date,end=new Date(`${date}T12:00:00Z`);end.setUTCDate(end.getUTCDate()+summary.config.days-1);for(const id of ['flow-date','route-date']){$(id).min=date;$(id).max=end.toISOString().slice(0,10);if(!$(id).value||prior!==summary.fingerprint)$(id).value=date;}
  for(const [id,value] of [['gen-agents',summary.config.agents],['gen-days',summary.config.days],['gen-seed',summary.config.seed],['gen-date',summary.config.date],['gen-cameras',summary.config.cameras],['gen-car',summary.config.car_share*100],['gen-transfers',summary.config.max_transfers??2],['gen-detection',summary.config.detection*100],['gen-noise',summary.config.noise*10]])$(id).value=value;updateRanges();}
function invalidateFlow(){state.flow=null;state.flowRequest++;$('metric-people').textContent='—';$('metric-interval').textContent='Параметры изменены';$('result-people').innerHTML='— <small>человек</small>';$('result-ci').textContent='Нажмите «Рассчитать поток»';$('result-observed').textContent='—';$('result-inferred').textContent='—';$('hourly-empty').hidden=false;hourlyChart?.destroy();hourlyChart=null;$('source-bars').innerHTML='<p class="empty-copy">Рассчитайте поток с новыми параметрами.</p>';clearLayer('flow-map:selected');$('comparison').hidden=true;}
function renderFlow(result){state.flow=result;const suppressed=result.suppressed;$('metric-people').textContent=suppressed?'Скрыто':fmt(result.people);$('metric-interval').textContent=suppressed?'k-анонимность · k = 10':`${moscowTime(result.from)}–${moscowTime(result.to)} · МСК`;$('result-people').innerHTML=suppressed?'Группа скрыта':`${fmt(result.people)} <small>человек</small>`;$('result-ci').textContent=suppressed?'Меньше 10 наблюдённых субъектов':`${fmt(result.ci90[0])} – ${fmt(result.ci90[1])} · 90% доверительный интервал`;$('result-observed').textContent=fmt(result.observed);$('result-inferred').textContent=fmt(result.inferred);$('result-method').innerHTML=`${icon('info')}<span>${suppressed?esc(result.message):result.method==='chapman'?'Метод Чепмена · пересечение двух каналов наблюдения. Зависимость каналов может влиять на оценку.':'Поправка на покрытие · данных для оценки Чепмена недостаточно.'}</span>`;renderSelected();renderHourly(result.by_hour||[]);renderSources(result.by_source||[]);if(suppressed)toast(result.message);}
function renderHourly(items){hourlyChart?.destroy();$('hourly-empty').hidden=items.some(x=>x.people!=null);if(!window.Chart)return;Chart.defaults.font.family="Manrope, system-ui, sans-serif";Chart.defaults.color='#9aa7b7';Chart.defaults.font.size=10;hourlyChart=new Chart($('hourly-chart'),{type:'bar',data:{labels:items.map(x=>`${String(x.hour).padStart(2,'0')}:00`),datasets:[{data:items.map(x=>x.people),backgroundColor:items.map(x=>x.people===Math.max(...items.map(i=>i.people||0))?'#a5cb58':'#cde4a4'),hoverBackgroundColor:'#adc969',borderRadius:4,barPercentage:.64,categoryPercentage:.82}]},options:{responsive:true,maintainAspectRatio:false,plugins:{legend:{display:false},tooltip:{backgroundColor:'#203349',padding:11,callbacks:{label:ctx=>`${fmt(ctx.raw)} человек`}}},scales:{x:{grid:{display:false},border:{display:false},ticks:{maxTicksLimit:12,maxRotation:0}},y:{beginAtZero:true,border:{display:false},grid:{color:'#f0f3f6'},ticks:{maxTicksLimit:4,padding:10}}}}});}
function renderSources(items){const max=Math.max(1,...items.map(x=>x.count||0));$('source-bars').innerHTML=items.length?items.map((x,i)=>`<div class="source-item">${icon(sourceIcons[i])}<span>${esc(x.name)}</span><strong>${x.count==null?'&lt; 10':fmt(x.count)}</strong><div class="source-progress"><div style="width:${Math.max(0,(x.count||0)/max*100)}%;background:${sourceColors[i]}"></div></div></div>`).join(''):'<p class="empty-copy">Данные скрыты по порогу k-анонимности.</p>';}
async function calculateFlow(){if(!state.ready)return toast('Дождитесь завершения генерации модели.');const id=++state.flowRequest;const query=currentQuery();await busy($('calculate-flow'),async()=>{const result=await api('/flow/count',query);if(id!==state.flowRequest)return;renderFlow(result);$('comparison').hidden=true;});}
async function loadData(){const summary=await api('/summary');updateSummary(summary);if(!summary.ready)return;const [network,observers]=await Promise.all([state.network?Promise.resolve(state.network):api('/map/edges'),api('/observers')]);state.network=network;state.observers=observers.observers;fillManualObservers();for(const id of Object.keys(state.maps))renderNetwork(id);if(state.maps['route-map'])loadMetro();renderSelected();renderObserverList();if(state.view==='route'&&state.session?.role==='operator')await loadExamples();await calculateFlow();}
const headings={flow:['Аналитика потоков','От отдельных наблюдений — к полной картине движения.'],route:['Маршруты субъектов','Восстановите путь по разрозненным наблюдениям.'],observers:['Источники и покрытие','Поймите, где система видит движение и что остаётся за кадром.'],quality:['Качество и аудит','Измерьте точность алгоритмов на синтетическом эталоне.']};
function navigate(view){if(!headings[view])view='flow';state.view=view;document.querySelectorAll('.view').forEach(el=>el.classList.toggle('active',el.id===`view-${view}`));document.querySelectorAll('[data-view]').forEach(el=>{el.classList.toggle('active',el.dataset.view===view);if(el.dataset.view===view)el.setAttribute('aria-current','page');else el.removeAttribute('aria-current');});$('page-title').textContent=headings[view][0];$('page-subtitle').textContent=headings[view][1];history.replaceState(null,'',`#${view}`);applyAccess();requestAnimationFrame(()=>{const id=view==='flow'?'flow-map':view==='route'?'route-map':view==='observers'?'observer-map':null;if(id){const map=createMap(id);map?.invalidateSize();if(view==='flow')renderSelected();if(view==='observers')renderObserverList();}if(view==='route'&&state.session?.role==='operator'&&state.ready)loadExamples().catch(e=>toast(e.message,true));});}
function accessCard(container,role,title,copy){container.innerHTML=`${icon('lock')}<h2>${title}</h2><p>${copy}</p><button class="btn btn-primary" data-access-role="${role}">Войти как ${role==='operator'?'оператор':'руководитель'}</button>`;container.querySelector('button').onclick=()=>changeRole(role);}
function applyAccess(){const role=state.session?.role;$('route-access').hidden=role==='operator';$('route-content').hidden=role!=='operator';$('quality-access').hidden=role==='manager';$('quality-content').hidden=role!=='manager';accessCard($('route-access'),'operator','Индивидуальные маршруты доступны оператору','Каждый запрос требует основания и записывается в журнал аудита. Все субъекты в этой модели синтетические.');accessCard($('quality-access'),'manager','Оценка качества доступна руководителю','Сравните восстановленные маршруты и оценки потока с изолированным эталоном симулятора.');$('generator-role-note').hidden=role==='manager';$('run-generator').disabled=role!=='manager'||state.jobWasRunning;$('role').value=role||'analyst';$('avatar').textContent=role==='operator'?'О':role==='manager'?'Р':'А';if(!state.session?.demo){document.querySelectorAll('[data-access-role]').forEach(el=>el.textContent='Войти с паролем');$('become-manager').textContent='Войти с паролем руководителя';}}
let pendingRole;
async function changeRole(role,password){if(state.session&&!state.session.demo&&password===undefined){pendingRole=role;$('password-dialog').showModal();$('role-password').focus();return;}try{state.session=await api('/login',{role,password:password||''});applyAccess();if(role!=='operator'){state.route=null;clearRoute();stopManualPicking();$('manual-route-form').reset();$('subject-id').value='';$('route-date').onchange=null;$('subject-example').innerHTML='<option value="">Синтетические субъекты</option>';}if(role!=='manager'){state.quality=null;renderQuality();$('audit-table').innerHTML='';}navigate(state.view);toast(`Роль: ${$('role').selectedOptions[0].textContent}`);}catch(e){toast(e.message,true);if(state.session)$('role').value=state.session.role;}}
async function loadExamples(){
  const session=state.session;
  const {subjects}=await api('/subjects/examples');
  if(state.session!==session||session.role!=='operator')return;
  const picker=$('subject-example'), date=$('route-date');
  function showExamples(){
    const selected=picker.value;
    picker.replaceChildren(new Option('Выберите субъекта',''),...subjects.map(s=>{
      const details=[s.entity_id,kindNames[s.kind]];
      if(s.metro_days?.includes(date.value))details.push('метро');
      if(s.bus_days?.includes(date.value))details.push('автобус');
      details.push(fmt(s.observations)+' набл. за период');
      return new Option(details.join(' · '),String(s.entity_id));
    }));
    picker.value=selected;
  }
  date.onchange=showExamples;
  showExamples();
}
function clearRoute(){
  for(const name of ['route','anchors','zones','accuracy','misses'])clearLayer(`route-map:${name}`);
  $('route-timeline').className='timeline-empty';
  $('route-timeline').textContent='Постройте маршрут, чтобы изучить наблюдения.';
  $('route-summary').textContent=$('route-mode').value==='manual'?'Задайте позиции и время':'Выберите синтетического субъекта и период';
  $('route-confidence').textContent=$('route-mode').value==='manual'?'По опорным точкам':'По наблюдениям';
  $('anchor-count').textContent='0 точек';
  $('timeline-subtitle').textContent='Опорные точки, источники и точность положения';
  $('location-controls').hidden=true;
  $('evidence-results').hidden=true;
  for(const key of ['route-legend','evidence-variants','evidence-metrics','evidence-legs','route-gaps'])
    $(key).replaceChildren();
  $('show-all-routes').parentElement.hidden=true;
  $('locate-note').textContent='';
}
let manualPickingRow;
function stopManualPicking(){
  manualPickingRow?.querySelector('[data-pick]').setAttribute('aria-pressed','false');
  manualPickingRow=null;
  $('route-map').classList.remove('picking-position');
  $('manual-map-hint').hidden=true;
}
function pickManualPosition(event){
  if(!manualPickingRow)return;
  const {lat,lng}=event.latlng.wrap();
  manualPickingRow.querySelector('[data-lat]').value=lat.toFixed(6);
  manualPickingRow.querySelector('[data-lon]').value=lng.toFixed(6);
  const time=manualPickingRow.querySelector('[data-at]');
  stopManualPicking();
  time.focus({preventScroll:true});
}
function labelManualPoints(){
  const rows=[...$('manual-points').children];
  const observed=rows.filter(row=>!row.hasAttribute('data-miss')).length;
  rows.forEach((row,index)=>{
    const missed=row.hasAttribute('data-miss');
    row.querySelector('legend').textContent=missed?`Зона ${index+1} · нет обнаружений`:`Точка ${index+1}`;
    const remove=row.querySelector('[data-remove]');
    remove.hidden=!missed&&observed<=2;
    remove.setAttribute('aria-label',`Удалить ${missed?'зону':'точку'} ${index+1}`);
  });
  $('add-manual-point').disabled=$('add-manual-miss').disabled=rows.length>=60;
}
const evidenceSources={
  manual:['Ручное наблюдение',92,25],camera:['Камера',95,18],cell:['Вышка связи',60,380],
  fuel:['Заправка',88,65],transit:['Транспорт',85,45],store:['Магазин',80,80],airport:['Аэропорт',85,150],
};
const evidenceModes={walk:'Пешком',car:'Личное авто',stop:'Остановка',bus:'Автобус',metro:'Метро',taxi:'Такси',road:'По дороге'};
function fillManualObservers(){
  const options=state.observers.map(observer=>{
    const option=document.createElement('option');
    option.value=observer.code;
    option.label=observer.name;
    return option;
  });
  $('manual-observers').replaceChildren(...options);
  $('manual-cameras').replaceChildren(...options.filter((_,i)=>state.observers[i].type==='camera').map(option=>option.cloneNode()));
}
function setPointSource(row,source){
  row.querySelector('[data-source]').value=source;
  row.querySelector('[data-observer]').value='';
  const detection=row.querySelector('[data-p-detect]');
  if(row.hasAttribute('data-miss')){
    detection.value=90;
    row.querySelector('[data-radius]').value=source==='camera'?45:50;
  }else{
    detection.value='';
    row.querySelector('[data-confidence]').value=evidenceSources[source][1];
    row.querySelector('[data-accuracy]').value=evidenceSources[source][2];
  }
}
function addManualPoint(missed=false){
  const row=$('manual-point-template').content.firstElementChild.cloneNode(true);
  row.querySelectorAll(missed?'[data-observed]':'[data-missed]').forEach(label=>label.remove());
  const sourceInput=row.querySelector('[data-source]'), codeInput=row.querySelector('[data-observer]');
  const detection=row.querySelector('[data-p-detect]');
  if(missed){
    row.setAttribute('data-miss','');
    row.querySelector('[data-time-label]').textContent='Начало работы (МСК)';
    codeInput.setAttribute('list','manual-cameras');
    for(const option of [...sourceInput.options]){
      if(!['manual','camera'].includes(option.value))option.remove();
      else if(option.value==='manual')option.textContent='Общий';
    }
    detection.defaultValue='90';
    detection.required=true;
    const times=[...$('manual-points').querySelectorAll('fieldset:not([data-miss]) [data-at]')]
      .map(input=>input.value).filter(Boolean).sort();
    if(times.length>1){
      row.querySelector('[data-at]').value=times[0];
      row.querySelector('[data-until]').value=times.at(-1);
    }
  }
  sourceInput.onchange=()=>setPointSource(row,sourceInput.value);
  codeInput.onchange=()=>{
    const code=codeInput.value.trim().toUpperCase();
    if(!code)return;
    const observer=state.observers.find(item=>item.code.toUpperCase()===code);
    if(!observer||(missed&&observer.type!=='camera')){
      codeInput.value='';
      return toast(missed?'Выберите камеру из списка или задайте зону вручную.':'В реестре нет такого кода.',true);
    }
    const source=Object.hasOwn(evidenceSources,observer.type)?observer.type:'manual';
    setPointSource(row,source);
    codeInput.value=observer.code;
    row.querySelector('[data-lat]').value=observer.lat;
    row.querySelector('[data-lon]').value=observer.lon;
    detection.value=Number((observer.p_detect*100).toFixed(6));
    if(missed)row.querySelector('[data-radius]').value=observer.radius_m;
    else if(Number.isFinite(observer.accuracy_m))
      row.querySelector('[data-accuracy]').value=Math.max(5,Math.min(2000,Math.round(observer.accuracy_m)));
  };
  row.querySelector('[data-remove]').onclick=()=>{
    if(manualPickingRow===row)stopManualPicking();
    row.remove();
    labelManualPoints();
  };
  row.querySelector('[data-pick]').onclick=()=>{
    const active=manualPickingRow===row;
    stopManualPicking();
    if(active)return;
    manualPickingRow=row;
    row.querySelector('[data-pick]').setAttribute('aria-pressed','true');
    $('manual-map-hint').textContent='Нажмите на карту маршрута, чтобы задать координаты.';
    $('manual-map-hint').hidden=false;
    $('route-map').classList.add('picking-position');
    $('route-map').scrollIntoView({block:'nearest'});
  };
  $('manual-points').append(row);
  labelManualPoints();
  return row;
}
function changeRouteMode(){
  const manual=$('route-mode').value==='manual';
  $('route-form').hidden=manual;
  $('manual-route-form').hidden=!manual;
  stopManualPicking();
  state.route=null;
  clearRoute();
}
async function buildRoute(e){
  e.preventDefault();
  if(!state.ready)return toast('Дождитесь модели.');
  const session=state.session;
  await busy($('route-form').querySelector('button[type=submit]'),async()=>{
    const reason=$('route-reason').value.trim();
    if(reason.length<5)throw new Error('Укажите основание запроса.');
    const params=new URLSearchParams({type:$('subject-type').value,id:$('subject-id').value.trim(),reason});
    const resolved=await api(`/subject/resolve?${params}`);
    const date=$('route-date').value;
    const query=new URLSearchParams({...timeRange(date,'00:00','00:00'),reason});
    const route=await api(`/subject/${resolved.entity_id}/track?${query}`);
    if(state.session!==session||$('route-mode').value!=='subject')return;
    state.route={...route,reason,date};
    $('show-all-routes').checked=true;
    renderRoute();
  });
}
async function buildManualRoute(e){
  e.preventDefault();
  stopManualPicking();
  const session=state.session;
  await busy($('manual-route-form').querySelector('button[type=submit]'),async()=>{
    const reason=$('manual-reason').value.trim();
    if(reason.length<5)throw new Error('Укажите основание запроса.');
    const asMoscow=value=>`${value.length===16?value+':00':value}+03:00`;
    const points=[...$('manual-points').children].map(row=>{
      const point={lat:row.querySelector('[data-lat]').valueAsNumber,lon:row.querySelector('[data-lon]').valueAsNumber,
        at:asMoscow(row.querySelector('[data-at]').value),source:row.querySelector('[data-source]').value};
      const detection=row.querySelector('[data-p-detect]').valueAsNumber;
      if(Number.isFinite(detection))point.p_detect=detection/100;
      if(row.hasAttribute('data-miss')){
        point.detected=false;
        point.radius_m=row.querySelector('[data-radius]').valueAsNumber;
        point.until=asMoscow(row.querySelector('[data-until]').value);
        if(Date.parse(point.until)<=Date.parse(point.at))throw new Error('В зоне без обнаружений конец работы должен быть позже начала.');
      }else{
        point.confidence=row.querySelector('[data-confidence]').valueAsNumber/100;
        point.accuracy_m=row.querySelector('[data-accuracy]').valueAsNumber;
      }
      return point;
    });
    state.route=null;
    clearRoute();
    const route=await api('/route/manual',{reason,points,profile:$('manual-profile').value});
    if(state.session!==session||$('route-mode').value!=='manual')return;
    state.route={...route,missZones:points.filter(point=>point.detected===false)};
    $('show-all-routes').checked=true;
    renderRoute();
  });
}
const routeDemo=[
  [55.6743754,37.62638648,'10:00:00','manual',100,12],
  [55.67327452,37.62680715,'10:01:35','camera',96,12],
  [55.67327452,37.62680715,'10:03:35','fuel',97,18],
  [55.6869,37.6405,'10:03:39','cell',20,300],
  [55.6674198,37.6289745,'10:04:24','camera',100,12],
];
function loadManualDemo(detour=false){
  stopManualPicking();
  $('manual-points').replaceChildren();
  $('manual-profile').value=detour?'car':'auto';
  const points=detour?[
    [55.6743754,37.62638648,'10:00:00','manual',100,40],
    [55.6549,37.6488,'10:25:00','manual',100,40],
  ]:routeDemo;
  for(const [lat,lon,time,source,confidence,accuracy] of points){
    const row=addManualPoint();
    setPointSource(row,source);
    row.querySelector('[data-lat]').value=lat;
    row.querySelector('[data-lon]').value=lon;
    row.querySelector('[data-at]').value='2026-10-13T'+time;
    row.querySelector('[data-confidence]').value=confidence;
    row.querySelector('[data-accuracy]').value=accuracy;
  }
  if(detour){
    const zone=addManualPoint(true);
    setPointSource(zone,'camera');
    zone.querySelector('[data-lat]').value=55.6619265;
    zone.querySelector('[data-lon]').value=37.6336463;
  }
  $('manual-reason').value='Демонстрация реконструкции по синтетическим наблюдениям';
  $('manual-route-form').requestSubmit();
}
function displayedRoute(){
  const route=state.route;
  return route?.variants?{...route,...route.variants[route.variantIndex??0]}:route;
}
async function loadMetro(){
  if(state.metroLoading)return;
  state.metroLoading=true;
  try{
    state.metro??=await api('/map/metro');
    $('show-metro').parentElement.hidden=!state.metro.features.length;
    renderMetro();
  }catch{
    toast('Схема метро недоступна. Дорожная карта продолжает работать.');
  }finally{state.metroLoading=false;}
}
function renderMetro(){
  clearLayer('route-map:metro');
  if(!$('show-metro').checked||!state.metro)return;
  const color='#8f4885';
  state.layers['route-map:metro']=L.geoJSON(state.metro,{
    style:{color,weight:3,opacity:.75},
    pointToLayer:(_,p)=>L.circleMarker(p,{radius:5,fillColor:'#fff',fillOpacity:1}),
    onEachFeature:(f,layer)=>layer.bindTooltip('Метро · '+esc(f.properties.name)),
  }).addTo(state.maps['route-map']);
}
function fitRoute(){
  const target=['route','anchors','metro','roads'].map(key=>state.layers[`route-map:${key}`])
    .find(layer=>layer?.getBounds().isValid());
  if(target)state.maps['route-map'].fitBounds(target.getBounds(),{padding:[42,42],maxZoom:16,animate:false});
}
function showEvidenceAccuracy(){
  clearLayer('route-map:accuracy');
  const route=displayedRoute(), map=state.maps['route-map'];
  if(!route||!map||!$('show-accuracy').checked)return;
  state.layers['route-map:accuracy']=L.layerGroup(route.anchors.filter(p=>p.accuracy_m>0).map(point=>
    L.circle([point.lat,point.lon],{radius:point.accuracy_m,interactive:false,weight:1,dashArray:'4,4',
      color:point.used===false?'#b35f79':'#5e83ae',fillOpacity:.07}))).addTo(map);
}
function showMissZones(zones,map){
  if(!zones?.length)return;
  state.layers['route-map:misses']=L.layerGroup(zones.map(zone=>{
    const location=[zone.lat,zone.lon];
    const label=`<strong>Без обнаружений · ${zone.source==='camera'?'камера':'общая зона'}</strong>
      ${manualDateTime.format(new Date(zone.at))} – ${manualDateTime.format(new Date(zone.until))} МСК<br>
      Радиус ${fmt(zone.radius_m)} м · срабатывание ${pct(zone.p_detect)}`;
    return L.circle(location,{radius:zone.radius_m,renderer:state.routeRenderer,className:'route-miss',
      color:'#b44622',weight:2,dashArray:'6,4',fillOpacity:.12}).bindPopup(label);
  })).addTo(map);
}
function durationLabel(value){
  if(!Number.isFinite(value))return '—';
  const seconds=Math.round(value);
  if(seconds>=3600)return `${fmt(Math.floor(seconds/3600))} ч ${fmt(Math.floor(seconds/60)%60)} мин`;
  return seconds<60?`${fmt(seconds)} с`:`${fmt(Math.floor(seconds/60))} мин ${fmt(seconds%60)} с`;
}
const manualDateTime=new Intl.DateTimeFormat('ru-RU',{timeZone:'Europe/Moscow',dateStyle:'short',timeStyle:'medium'});
const routeColors=['#00804b','#1762da','#783cbb'];
const variantTitle=index=>index?`Альтернатива ${index}`:'Основной';
const timeSpan=p=>`${moscowTime(p.from_ms)}–${moscowTime(p.to_ms)}`;
function legTitle(p){
  const mode=evidenceModes[p.mode]??'Участок';
  const lines=p.mode==='metro'&&p.lines?.length?' · '+[...new Set(p.lines)].map(esc).join(' → '):'';
  return mode+lines+(p.transfers?` · пересадок ${fmt(p.transfers)}`:'');
}
function renderGaps(route){
  const gaps=route.gaps??[];
  const panel=$('route-gaps');
  panel.hidden=!route.long_gaps&&!route.unresolved;
  if(panel.hidden)return;
  panel.innerHTML=[
    route.long_gaps?`Интервалы более двух часов · ${fmt(route.long_gaps)}. Путь предположительный. Данных об остановках нет.`:'',
    route.unresolved?`Интервалы без согласованного пути · ${fmt(route.unresolved)}.`:'',
    ...gaps.map(gap=>`<b>${timeSpan(gap)}</b> · ${durationLabel(gap.elapsed_s)} между отметками · ${gap.resolved?'в пути по модели '+durationLabel(gap.duration_s):'путь неизвестен'}`),
  ].filter(Boolean).join('<br>');
}
function renderEvidencePanel(route){
  const current=route.variantIndex??0;
  $('evidence-results').hidden=false;
  $('evidence-variants').replaceChildren(...(route.variants??[]).map((variant,index)=>{
    const button=document.createElement('button');
    button.type='button';
    button.className='evidence-variant';
    button.style.setProperty('--route-color',routeColors[index]);
    button.setAttribute('aria-pressed',String(index===current));
    const title=document.createElement('strong');
    title.textContent=variantTitle(index);
    const detail=document.createElement('small');
    const info=[`${(variant.distance_m/1000).toFixed(2)} км`,durationLabel(variant.duration_s)];
    if(variant.used!=null)info.push(`${variant.used} из ${variant.anchors.length} точек`);
    if(variant.score!=null)info.push(`потери ${variant.score.toFixed(2)}`);
    detail.textContent=info.join(' · ');
    button.append(title,detail);
    button.onclick=()=>{
      state.route.variantIndex=index;
      renderRoute();
      $('evidence-variants').children[index].focus({preventScroll:true});
    };
    return button;
  }));
  const metrics=[];
  if(route.used!=null)metrics.push(`Учтено ${route.used} из ${route.anchors.length}`);
  if(route.duration_s!=null)metrics.push(`Движение ${durationLabel(route.duration_s)}`);
  if(route.stationary_s!=null)metrics.push(`Остановки ${durationLabel(route.stationary_s)}`);
  if(route.score!=null)metrics.push(`Потери модели ${route.score.toFixed(2)}`);
  if(route.miss_loss>0||route.missZones?.length)
    metrics.push(`Из них за отсутствие обнаружений ${(route.miss_loss??0).toFixed(2)}`);
  $('evidence-metrics').innerHTML=metrics.map(text=>`<span class="tag">${text}</span>`).join('');
  renderGaps(route);
  $('evidence-legs').innerHTML=route.geojson.features.map(({properties:p})=>{
    const interval=p.from_ms==null?'':timeSpan(p)+' · ';
    const details=p.mode==='stop'?durationLabel(p.elapsed_s):fmt(p.distance_m)+' м';
    const note=p.uncertain?' · путь предположительный':'';
    return `<div class="evidence-mode ${esc(p.mode)}"><strong>${legTitle(p)}</strong><span>${interval}${details}${note}</span></div>`;
  }).join('');
}
function drawRoutes(route,map){
  const selected=route.variantIndex??0;
  const variants=route.variants?.length?route.variants:[route];
  const all=$('show-all-routes');
  all.parentElement.hidden=variants.length<2;
  const layers=state.layers['route-map:route']=L.featureGroup().addTo(map);
  const keys=[];
  const flags=new Set();
  // Wider alternatives underneath leave a coloured border on coincident geometry.
  for(let i=variants.length-1;i>=0;i--){
    if(!all.checked&&i!==selected)continue;
    const color=routeColors[i];
    const geometry=variants[i].geojson;
    if(!geometry.features.length)continue;
    keys.unshift(`<span style="--key:${color}">${variantTitle(i)}</span>`);
    L.geoJSON(geometry,{
      renderer:state.routeRenderer,className:`route-variant-${i}`,
      style:({properties:p})=>({
        color,weight:5+(all.checked?i*3:0)+(i===selected?1:0),opacity:i===selected?1:.68,
        dashArray:p.uncertain?'12 8':p.mode==='walk'?'2 7':undefined,
      }),
      pointToLayer:(_,point)=>L.circleMarker(point,{renderer:state.routeRenderer,radius:10,fillColor:'#fff',fillOpacity:1}),
      onEachFeature:({properties:p},layer)=>{
        flags.add(p.mode);
        if(p.uncertain)flags.add('uncertain');
        const duration=durationLabel(p.mode==='stop'?p.elapsed_s:p.duration_s);
        const info=p.uncertain?`<br>Интервал между отметками ${durationLabel(p.elapsed_s)}. Путь предположительный.`:'';
        layer.bindPopup(`<strong>${variantTitle(i)} · ${legTitle(p)}</strong>${duration}${info}`);
      },
    }).addTo(layers);
  }
  if(flags.has('walk'))keys.push('<span class="key-walk">Пешком</span>');
  if(flags.has('stop'))keys.push('<span class="key-stop">Остановка</span>');
  if(flags.has('uncertain'))keys.push('<span class="key-gap">Неопределённый путь</span>');
  if(route.anchors.some(p=>p.used===false))keys.push('<span class="key-skipped">Не учтено</span>');
  if(route.missZones?.length)keys.push('<span class="key-miss">Нет обнаружений</span>');
  $('route-legend').innerHTML=keys.join('');
}
function renderRoute(){
  clearRoute();
  const route=displayedRoute();
  if(!route)return;
  const manual=route.mode==='manual', evidence=route.model==='evidence';
  const map=createMap('route-map');
  map.invalidateSize();
  drawRoutes(route,map);
  showMissZones(route.missZones,map);
  const anchors=L.featureGroup();
  const label=o=>manual?manualDateTime.format(o.ts_ms):moscowTime(o.ts);
  const source=o=>{
    if(o.mode==='metro')return `Метро · ${o.validation==='entry'?'вход':'выход'} · ${esc(o.station)}`;
    if(o.mode==='bus')return 'Автобус · посадка';
    if(evidence)return evidenceSources[o.source]?.[0]??'Наблюдение';
    return manual?'Заданная позиция':sourceNames[o.source_id-1]??'Наблюдение';
  };
  const accuracy=o=>{
    if(manual&&!evidence)return `До дороги ${fmt(o.snap_distance_m)} м`;
    return [`±${fmt(o.accuracy_m)} м`,o.confidence!=null?`уверенность ${pct(o.confidence)}`:'',
      o.p_detect!=null?`срабатывание ${pct(o.p_detect)}`:''].filter(Boolean).join(' · ');
  };
  route.anchors.forEach((o,i)=>L.circleMarker([o.lat,o.lon],{
    renderer:state.routeRenderer,
    radius:i===0||i===route.anchors.length-1||evidence?6:4,weight:2,color:o.used===false?'#a54d69':'#fff',
    fillColor:o.used===false?'#e1b5c3':i===0?'#8fac5d':'#6289c1',fillOpacity:o.used===false?.75:1,
  }).bindPopup(`<strong>${label(o)}</strong>${source(o)}<br>${accuracy(o)}${o.reason?'<br>'+esc(o.reason):''}`).addTo(anchors));
  anchors.addTo(map);
  state.layers['route-map:anchors']=anchors;
  fitRoute();
  showEvidenceAccuracy();
  if(route.variants?.length||route.unresolved||route.long_gaps)renderEvidencePanel(route);
  const length=`${(route.distance_m/1000).toFixed(2)} км`;
  const selected=route.variants?.length>1?variantTitle(route.variantIndex??0)+' · ':'';
  if(manual){
    $('route-confidence').textContent=evidence?'Оценка по наблюдениям':'Предполагаемый путь';
    $('route-summary').textContent=`${selected}По заданным точкам · ${length} · ${durationLabel(route.duration_s)} движения`;
    $('timeline-subtitle').textContent='Заданные позиции · МСК';
  }else{
    $('route-confidence').textContent=`Достоверность ${pct(route.confidence)}`;
    const summary=route.geojson.features.length?`${length} · ${route.observations} наблюдений · ${route.rejected} отклонено`
      :route.anchors.length?'Недостаточно данных для непрерывного пути':'Нет наблюдений за выбранные сутки';
    $('route-summary').textContent=`${selected}Субъект ${route.entity_id} · ${summary}`;
    $('timeline-subtitle').textContent=`${route.date} · МСК · опорные точки ${route.anchors.length>80?'(показаны первые 80)':''}`;
  }
  $('anchor-count').textContent=`${route.anchors.length} точек`;
  $('route-timeline').className='timeline-points';
  $('route-timeline').innerHTML=route.anchors.slice(0,80).map((o,i)=>
    `<div class="timeline-point${o.used===false?' excluded':''}"><strong>${label(o)}</strong><span>${source(o)}</span><span>${accuracy(o)}</span>${evidence?`<span>${o.used?'Учтено':esc(o.reason)}</span>`:''}<button data-anchor="${i}">Показать на карте</button></div>`).join('');
  $('location-controls').hidden=manual;
}
async function locateSubject(){if(!state.route||state.route.mode==='manual')return toast('Выберите маршрут субъекта.');await busy($('locate-button'),async()=>{const query=new URLSearchParams({at:`${state.route.date}T${$('locate-time').value}:00+03:00`,reason:state.route.reason});const result=await api(`/subject/${state.route.entity_id}/locate?${query}`);clearLayer('route-map:zones');if(!result.zones.length)return toast(result.message||'Нет данных для оценки положения');const group=L.layerGroup();result.zones.forEach((z,i)=>L.circle([z.lat,z.lon],{radius:z.radius_m,color:'#9cb76d',weight:2,fillColor:'#b6d385',fillOpacity:.20}).bindPopup(`<strong>Зона ${i+1}</strong>Вероятность: ${pct(z.probability)}<br>H3: ${z.h3}`).addTo(group));group.addTo(state.maps['route-map']);state.layers['route-map:zones']=group;const z=result.zones[0];state.maps['route-map'].setView([z.lat,z.lon],12);$('locate-note').textContent=result.stale?'Последнее наблюдение старше 2 часов':`Последнее наблюдение: ${moscowTime(result.last_observation)} · масса топ-3 ${pct(result.zones.reduce((s,z)=>s+z.probability,0))}`;});}
async function evaluateQuality(){
  if(!state.ready)return toast('Дождитесь модели.');
  await busy($('evaluate-button'),async()=>{
    const result=await api('/quality/report');
    if(state.session?.role!=='manager')return;
    if(result.fingerprint!==state.summary?.fingerprint)return toast('Модель обновилась. Повторите оценку.');
    state.quality=result;
    renderQuality();
    await refreshAudit();
  });
}
function qualitySampleDate(sample){return sample.from?moscowDate(sample.from):'';}
function renderQuality(){
  const report=state.quality;
  const m=report?.metrics;
  const metrics=m?[
    ['Рёбра маршрута по длине',m.route_edge_recall,.8],
    ['Точность связки ID',m.identity_precision,.95],
    ['Ошибка потока · MAPE',m.flow_mape,.15,true],
    ['Покрытие 90% интервала',m.ci90_coverage,.85],
  ]:[];
  $('quality-metrics').innerHTML=metrics.map(([label,value,target,lower])=>{
    const met=lower?value<=target:value>=target;
    const status=value==null?'Нет данных':met?'Цель достигнута':lower?'Порог превышен':'Ниже цели';
    const style=value==null?'':met?'pass-tag':'fail-tag';
    return `<article class="metric">
      <div class="metric-label">${label}</div><div class="metric-number">${pct(value)}</div>
      <div class="metric-meta"><span class="tag ${style}">${status}</span>
      <span>${lower?'≤':'≥'} ${Math.round(target*100)}%</span></div></article>`;
  }).join('');
  $('quality-details').hidden=!m;
  if(m){
    const meters=n=>n==null?'—':`${fmt(n)} м`;
    $('quality-median').textContent=meters(m.position_median_m);
    $('quality-mean').textContent=meters(m.position_mean_m);
    $('quality-size').textContent=`Маршрутов за период — ${fmt(report.route_samples)} · окон с ненулевым эталоном — ${fmt(report.flow_samples)}`;
  }
  $('evaluation-split').textContent=report?.split??'Ожидает расчёта';
  const dateSelect=$('quality-day'), previousDate=dateSelect.value;
  const dates=[...new Set((report?.samples??[]).map(qualitySampleDate).filter(Boolean))].sort();
  dateSelect.replaceChildren(...dates.map(date=>new Option(date.split('-').reverse().join('.'),date)));
  if(dates.includes(previousDate))dateSelect.value=previousDate;
  const areaSelect=$('quality-area'), previousArea=areaSelect.value;
  const areas=[...new Set((report?.samples??[]).map(s=>s.area))];
  areaSelect.replaceChildren(new Option('Все участки',''),...areas.map(a=>new Option(areaNames[a]??a,a)));
  if(areas.includes(previousArea))areaSelect.value=previousArea;
  $('quality-filter').hidden=!areas.length;
  const unavailable=report?.unavailable_areas??[];
  $('quality-warnings').textContent=unavailable.map(({area,reason})=>`${areaNames[area]??area} — ${reason}`).join('. ');
  $('quality-warnings').hidden=unavailable.length===0;
  renderQualitySamples();
}
function renderQualitySamples(){
  const date=$('quality-day').value, area=$('quality-area').value;
  const rows=(state.quality?.samples??[]).filter(s=>
    (!date||qualitySampleDate(s)===date)&&(!area||s.area===area)
  ).map(sample=>({
    sample,
    area:areaNames[sample.area]??sample.area,
    interval:sample.from&&sample.to?`${moscowTime(sample.from)}–${moscowTime(sample.to)}`:`${String(sample.hour).padStart(2,'0')}:00`,
  }));
  const valid=rows.filter(({sample})=>sample.truth>0);
  const hits=valid.filter(({sample})=>sample.covered).length;
  $('quality-selection').hidden=!rows.length;
  $('quality-selection').textContent=valid.length
    ?`Попаданий в интервал — ${hits} из ${valid.length} · учтены только окна с ненулевым эталоном`
    :'Все эталоны равны нулю. Эти окна исключены из MAPE и покрытия.';
  $('quality-table').innerHTML=rows.map(({sample:s,area,interval})=>
    `<tr><td>${esc(area)}</td><td>${interval}</td><td>${fmt(s.truth)}</td><td>${fmt(s.estimate)}</td><td>${s.ci90.map(fmt).join(' – ')}</td><td>${pct(s.truth?s.error:null)}</td><td><span class="tag ${s.covered?'pass-tag':'fail-tag'}">${s.covered?'Да':'Нет'}</span></td></tr>`
  ).join('');
  const empty=$('quality-empty');
  empty.textContent=state.quality?'Нет контрольных окон.':'Запустите оценку качества на текущем наборе данных.';
  empty.hidden=rows.length>0;
  qualityChart?.destroy();
  qualityChart=null;
  if(!rows.length||!window.Chart)return;
  qualityChart=new Chart($('quality-chart'),{
    type:'bar',
    data:{
      labels:rows.map(row=>area?row.interval:[row.area,row.interval]),
      datasets:[
        {label:'Эталон',data:rows.map(({sample})=>sample.truth),backgroundColor:'#5279b1',borderRadius:4,maxBarThickness:44},
        {label:'Оценка',data:rows.map(({sample})=>sample.estimate),backgroundColor:'#9bc55a',borderRadius:4,maxBarThickness:44},
      ],
    },
    options:{responsive:true,maintainAspectRatio:false,animation:false,
      plugins:{legend:{position:'top',align:'end',labels:{usePointStyle:true,pointStyle:'circle',boxWidth:7,color:'#435774',font:{size:11}}}},
      scales:{x:{grid:{display:false},border:{display:false},ticks:{maxRotation:35,color:'#435774',font:{size:10}}},y:{beginAtZero:true,border:{display:false},grid:{color:'#eff3f6'}}},
    },
  });
}
function exportQuality(){
  if(!state.quality)return toast('Сначала запустите оценку качества.');
  const columns=['Участок','Час МСК','Эталон','Оценка','Нижняя граница','Верхняя граница','Ошибка','Попадание','Начало окна ISO 8601','Конец окна ISO 8601'];
  const rows=state.quality.samples.map(s=>[areaNames[s.area]??s.area,s.hour,s.truth,s.estimate,...s.ci90,s.truth?s.error:null,s.covered,s.from,s.to]);
  download('trassa-quality.csv',csv([columns,...rows]));
}
async function refreshAudit(){try{const r=await api('/audit');$('audit-table').innerHTML=r.entries.slice(-30).reverse().map(x=>`<tr><td>${moscowTime(x.ts)}</td><td>${esc(x.user)}</td><td>${esc(x.action)}</td><td>${x.entity_id||'—'}</td><td>${esc(x.reason)}</td></tr>`).join('')||'<tr><td colspan="5">В журнале пока нет записей</td></tr>';}catch(e){toast(e.message,true);}}
function openGenerator(){drawerFocus=document.activeElement;$('generator').hidden=false;$('drawer-overlay').hidden=false;document.body.style.overflow='hidden';applyAccess();$('close-generator').focus();}
function closeGenerator(){$('generator').hidden=true;$('drawer-overlay').hidden=true;document.body.style.overflow='';drawerFocus?.focus();}
function updateRanges(){
  $('detection-output').textContent=`${$('gen-detection').value}%`;
  $('transfers-output').textContent=$('gen-transfers').value;
  $('cameras-output').textContent=$('gen-cameras').value;$('car-output').textContent=`${$('gen-car').value}%`;const n=Number($('gen-noise').value)/10;$('noise-output').textContent=n===0?'Без шума':`${n<.7?'Низкие':n>1.5?'Повышенные':'Обычные'} · ×${n.toFixed(1)}`;}
async function runGenerator(e){e.preventDefault();if(state.session?.role!=='manager')return toast('Переключитесь на роль руководителя.',true);const config={agents:Number($('gen-agents').value),days:Number($('gen-days').value),date:$('gen-date').value,seed:Number($('gen-seed').value),cameras:Number($('gen-cameras').value),car_share:Number($('gen-car').value)/100,noise:Number($('gen-noise').value)/10,detection:Number($('gen-detection').value)/100,max_transfers:Number($('gen-transfers').value),scenario:state.scenario};try{await api('/simulation/start',config);state.jobWasRunning=true;showJob({running:true,progress:0,stage:'Запуск модели'});banner('Новая модель создаётся в фоне. Текущие данные доступны до завершения.');toast('Генерация запущена. Панель можно закрыть.');}catch(e){toast(e.message,true);}}
function showJob(job){$('generator-progress').hidden=!job.running&&job.progress!==1;$('generator-stage').textContent=job.stage;$('generator-percent').textContent=`${Math.round(job.progress*100)}%`;$('generator-progress-bar').style.width=`${job.progress*100}%`;$('run-generator').disabled=job.running||state.session?.role!=='manager';$('cancel-generation').hidden=!job.running;}
async function poll(){try{const job=await api('/simulation/status');showJob(job);if(job.running){state.jobWasRunning=true;banner(`${state.ready?'Новая модель':'Первая модель'} · ${job.stage} · ${Math.round(job.progress*100)}%`);}else if(state.jobWasRunning||!state.ready){const hadModel=state.ready;state.jobWasRunning=false;if(job.error){banner(job.error,true);if(hadModel)toast(job.error,true);}else{banner('');state.flow=null;if(state.route?.mode!=='manual'){state.route=null;clearRoute();}await loadData();toast('Модель готова. Можно исследовать потоки и маршруты.');}}}catch(e){banner(`Нет связи с сервером: ${e.message}`,true);}finally{pollTimer=setTimeout(poll,1800);}}
function exportReport(){if(state.view==='route'){if(!state.route)return toast('Сначала постройте маршрут.');return download(`route-${state.route.entity_id??'manual'}.geojson`,JSON.stringify(displayedRoute().geojson,null,2),'application/geo+json');}if(state.view==='quality')return exportQuality();if(state.view==='observers'){return download('trassa-observers.csv',csv([['Код','Название','Тип','Формат','Широта','Долгота','Вероятность регистрации','Погрешность м'],...state.observers.map(o=>[o.code,o.name,o.type,o.format,o.lat,o.lon,o.p_detect,o.accuracy_m])]));}if(!state.flow||state.flow.suppressed)return toast('Рассчитайте поток для доступной по k-анонимности группы.');const r=state.flow;download('trassa-flow.csv',csv([['Показатель','Значение'],['Участок',$('map-area-label').textContent],['С',r.from],['До',r.to],['Оценка людей',r.people],['Наблюдено',r.observed],['Достроено',r.inferred],['CI 90% нижняя',r.ci90[0]],['CI 90% верхняя',r.ci90[1]],['Метод',r.method],[],['Час МСК','Оценка','Наблюдено'],...r.by_hour.map(x=>[x.hour,x.people,x.observed]),[],['Источник','Уникальные субъекты'],...r.by_source.map(x=>[x.name,x.count])]));}
async function compare(){if(!state.flow)return toast('Сначала рассчитайте поток.');await busy($('compare-button'),async()=>{const current=currentQuery(),other=$('area').value==='m4'?'kashira':'m4';const result=await api('/flow/compare',{queries:[current,{...current,segment:{area:other}}]});$('comparison').hidden=false;$('comparison').innerHTML=`<div class="panel-title">${icon('compare')}<h2>Сравнение участков</h2></div><div class="comparison-cards">${result.results.map((r,i)=>`<div class="comparison-card"><p>${i===0?esc($('map-area-label').textContent):areaNames[other]}</p><strong>${r.suppressed?'Группа скрыта':fmt(r.people)+' человек'}</strong><p>${r.suppressed?'Порог k = 10':`90% интервал: ${r.ci90.map(fmt).join(' – ')}`}</p></div>`).join('')}</div>`;$('comparison').scrollIntoView({behavior:'smooth',block:'nearest'});});}
// Event wiring is kept here so all controls have a single, reviewable action.
document.querySelectorAll('[data-view]').forEach(button=>button.onclick=()=>navigate(button.dataset.view));
$('role').onchange=()=>changeRole($('role').value);
for(const id of ['flow-date','time-from','time-to'])$(id).onchange=()=>{invalidateFlow();renderSelected();};
$('flow-form').onsubmit=e=>{e.preventDefault();calculateFlow().catch(e=>toast(e.message,true));};
$('area').onchange=()=>{invalidateFlow();if($('area').value!=='custom'){$('map-area-label').textContent=areaNames[$('area').value];state.flow=null;$('map-tip').innerHTML=`${icon('mouse')} Нажмите на дорогу, чтобы выбрать участок`;renderSelected();fitMap('flow-map');}document.querySelectorAll('[data-hours]').forEach(el=>el.classList.remove('active'));};
document.querySelectorAll('[data-hours]').forEach(button=>button.onclick=()=>{invalidateFlow();[$('time-from').value,$('time-to').value]=button.dataset.hours.split(',');renderSelected();document.querySelectorAll('[data-hours]').forEach(b=>b.classList.toggle('active',b===button));});
document.querySelectorAll('[data-basemap]').forEach(button=>button.onclick=()=>{state.basemap=button.dataset.basemap;document.querySelectorAll('[data-basemap]').forEach(b=>b.classList.toggle('active',b===button));const tile=state.layers['flow-map:tile'];state.maps['flow-map'].getPane('tilePane').style.filter=state.basemap==='dark'?'invert(.9) hue-rotate(175deg) saturate(.4)':'saturate(.45)';renderNetwork('flow-map');renderSelected();});
$('fit-map').onclick=()=>fitMap('flow-map');$('toggle-observers').onclick=()=>{state.observerLayer=!state.observerLayer;$('toggle-observers').setAttribute('aria-pressed',String(state.observerLayer));if(state.observerLayer)renderObservers('flow-map');else clearLayer('flow-map:observers');};
$('draw-polygon').onclick=()=>{if(state.drawing)return stopDrawing();state.drawing=true;state.draw=[];$('draw-actions').hidden=false;$('finish-draw').disabled=true;$('draw-polygon').setAttribute('aria-pressed','true');state.maps['flow-map'].getContainer().style.cursor='crosshair';$('draw-hint').textContent='Выберите минимум 3 точки на карте';};$('cancel-draw').onclick=stopDrawing;$('finish-draw').onclick=()=>{if(state.draw.length<3)return;const coords=[...state.draw,state.draw[0]];invalidateFlow();state.custom={geometry:{type:'Polygon',coordinates:[coords]}};$('area').value='custom';$('map-area-label').textContent='Выбранная зона';state.flow=null;stopDrawing();renderSelected();toast('Зона выбрана. Нажмите «Рассчитать поток».');};
$('observer-filters').onclick=e=>{const button=e.target.closest('[data-type]');if(!button)return;state.filter=button.dataset.type;document.querySelectorAll('[data-type]').forEach(b=>b.classList.toggle('active',b===button));renderObserverList();};$('observer-search').oninput=renderObserverList;$('coverage-toggle').onchange=()=>renderObservers();$('observer-list').onclick=e=>{const button=e.target.closest('[data-observer]');if(button)showObserver(state.observers.find(o=>o.id===Number(button.dataset.observer)));};
$('route-mode').onchange=changeRouteMode;
$('manual-route-form').onsubmit=buildManualRoute;
$('manual-demo').onclick=()=>loadManualDemo();
$('detour-demo').onclick=()=>loadManualDemo(true);
$('show-accuracy').onchange=showEvidenceAccuracy;
$('show-all-routes').onchange=renderRoute;
$('show-metro').onchange=renderMetro;
$('fit-route').onclick=fitRoute;
$('expand-route').hidden=!document.fullscreenEnabled;
$('expand-route').onclick=async()=>{
  try{
    if(document.fullscreenElement)await document.exitFullscreen();
    else await $('route-panel').requestFullscreen();
  }catch{toast('Браузер заблокировал полноэкранный режим.');}
};
$('route-panel').onfullscreenchange=()=>{
  const active=!!document.fullscreenElement;
  const button=$('expand-route');
  button.innerHTML=icon(active?'close':'expand');
  button.title=active?'Свернуть карту':'На весь экран';
  button.setAttribute('aria-label',button.title);
  state.maps['route-map']?.invalidateSize();
  if(state.route)fitRoute();
};
$('add-manual-point').onclick=()=>addManualPoint().querySelector('[data-lat]').focus();
$('add-manual-miss').onclick=()=>addManualPoint(true).querySelector('[data-observer]').focus();
addManualPoint();addManualPoint();
$('route-form').onsubmit=buildRoute;$('subject-example').onchange=()=>{if($('subject-example').value){$('subject-id').value=$('subject-example').value;$('subject-type').value='entity_id';}};$('route-timeline').onclick=e=>{const b=e.target.closest('[data-anchor]');if(!b||!state.route)return;const o=displayedRoute().anchors[Number(b.dataset.anchor)];state.maps['route-map'].setView([o.lat,o.lon],15);};$('locate-button').onclick=locateSubject;$('export-geojson').onclick=()=>{if(state.route)download(`route-${state.route.entity_id??'manual'}.geojson`,JSON.stringify(displayedRoute().geojson,null,2),'application/geo+json');else toast('Сначала постройте маршрут.');};
$('evaluate-button').onclick=evaluateQuality;$('quality-day').onchange=renderQualitySamples;
$('quality-area').onchange=renderQualitySamples;$('refresh-audit').onclick=refreshAudit;$('export-report').onclick=exportReport;$('compare-button').onclick=compare;
for(const id of ['open-generator','generate-top'])$(id).onclick=openGenerator;$('close-generator').onclick=closeGenerator;$('drawer-overlay').onclick=closeGenerator;$('become-manager').onclick=()=>changeRole('manager');for(const id of ['gen-cameras','gen-car','gen-noise','gen-detection','gen-transfers'])$(id).oninput=updateRanges;$('generator-form').onsubmit=runGenerator;$('cancel-generation').onclick=async()=>{try{await api('/simulation/cancel',{});toast('Отмена запрошена. Текущая модель сохранится.');}catch(e){toast(e.message,true);}};
document.querySelectorAll('[data-scenario]').forEach(button=>button.onclick=()=>{state.scenario=button.dataset.scenario;document.querySelectorAll('[data-scenario]').forEach(b=>b.classList.toggle('active',b===button));});
$('open-help').onclick=()=>$('help-dialog').showModal();$('close-help').onclick=()=>$('help-dialog').close();$('help-done').onclick=()=>$('help-dialog').close();$('password-form').onsubmit=async e=>{e.preventDefault();await changeRole(pendingRole,$('role-password').value);$('password-dialog').close();$('role-password').value='';};$('cancel-login').onclick=()=>{$('password-dialog').close();if(state.session)$('role').value=state.session.role;};
document.addEventListener('keydown',e=>{if(e.key==='Escape'){if(!$('generator').hidden)closeGenerator();if(state.drawing)stopDrawing();if(manualPickingRow)stopManualPicking();}if(e.key==='Tab'&&!$('generator').hidden){const controls=[...$('generator').querySelectorAll('button,input,select,textarea')].filter(el=>!el.disabled&&el.offsetParent!==null),first=controls[0],last=controls.at(-1);if(e.shiftKey&&document.activeElement===first){last.focus();e.preventDefault();}else if(!e.shiftKey&&document.activeElement===last){first.focus();e.preventDefault();}}});
window.addEventListener('hashchange',()=>navigate(location.hash.slice(1)));window.addEventListener('beforeunload',()=>clearTimeout(pollTimer));
async function init(){try{state.session=await api('/session');applyAccess();navigate(location.hash.slice(1)||'flow');const summary=await api('/summary');updateSummary(summary);if(summary.ready)await loadData();else{state.jobWasRunning=true;banner('Подготавливаем первую модель. Прогресс доступен в панели генератора.');}poll();}catch(e){banner(e.message,true);if(e.message.includes('вход')){pendingRole='analyst';$('password-dialog').showModal();}else setTimeout(init,3000);}}
init();
