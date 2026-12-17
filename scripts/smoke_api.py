#!/usr/bin/env python3
"""HTTP acceptance checks against a running local C++ server."""
import json,os,time,urllib.request,http.cookiejar
BASE=os.environ.get('TRASSA_BASE_URL','http://127.0.0.1:8080').rstrip('/')+'/api/v1'
jar=http.cookiejar.CookieJar();client=urllib.request.build_opener(urllib.request.HTTPCookieProcessor(jar));csrf=''
def req(path,body=None,expected=200):
 data=None if body is None else json.dumps(body).encode();headers={'Content-Type':'application/json','X-CSRF-Token':csrf};r=urllib.request.Request(BASE+path,data=data,headers=headers)
 try:
  with client.open(r,timeout=120) as out:code=out.status;result=json.load(out)
 except urllib.error.HTTPError as e:code=e.code;result=json.load(e)
 assert code==expected,(path,code,result)
 return result
session=req('/session');csrf=session['csrf']
for i in range(180):
 summary=req('/summary')
 if summary['ready']:break
 if i%10==0:print(req('/simulation/status'),flush=True)
 time.sleep(1)
assert summary['ready'],'Simulation did not finish'
print('Dataset:',summary['agents'],summary['observations'],summary['graph_edges'],flush=True)
network=req('/map/edges')['features'];assert network
coordinates=network[0]['geometry']['coordinates']
manual={'reason':'Учебное тестирование','points':[
 {'lat':coordinates[-1][1],'lon':coordinates[-1][0],'at':'2026-10-14T00:15:00+03:00'},
 {'lat':coordinates[0][1],'lon':coordinates[0][0],'at':'2026-10-13T23:59:00+03:00'},
]}
endpoints={key:{'lat':p[1],'lon':p[0]} for key,p in [('from',coordinates[0]),('to',coordinates[-1])]}
durations=[]
for hour in (8,13,18):
 at=f'2026-10-13T{hour:02d}:00:00+03:00'
 props=req('/route/shortest',dict(endpoints,at=at))['properties']
 assert props['traffic_model']=='base_speed'
 durations.append(props['duration_s'])
assert durations[0]>0 and len(set(durations))==1
observers = req('/observers')['observers']
assert observers and all(o['active_from'] < o['active_to'] for o in observers)
metro = req('/map/metro')['features']
assert any(f['geometry']['type'] == 'LineString' for f in metro)
stations = [f for f in metro if f['geometry']['type'] == 'Point']
assert stations and len(stations) == sum(o['station'] >= 0 for o in observers)
assert all(o['edge_id'] is None for o in observers if o['station'] >= 0)
assert 0 <= summary['config']['max_transfers'] <= 6
req('/subjects/examples',expected=403)
req('/route/manual',manual,expected=403)
query={'segment':{'area':'kashira'},'from':summary['from'],'to':summary['to']}
started=time.monotonic();flow=req('/flow/count',query);print('Flow:',flow.get('people'),'elapsed',round(time.monotonic()-started,2),flush=True)
assert 'suppressed' in flow
req('/flow/count',{'segment':{'area':'all'},'from':summary['to'],'to':summary['from']},expected=400)
req('/simulation/start',{},expected=403)
session=req('/login',{'role':'operator'});csrf=session['csrf']
subjects=req('/subjects/examples')['subjects'];assert len(subjects)>0
entity=subjects[0]['entity_id'];req(f'/subject/{entity}/track',expected=400)
from urllib.parse import urlencode
query=urlencode({'reason':'Учебное тестирование','from':summary['from'],'to':summary['to']})
started=time.monotonic();route=req(f'/subject/{entity}/track?'+query);print('Route:',len(route['anchors']),'anchors; elapsed',round(time.monotonic()-started,2),flush=True)
assert route['entity_id']==entity and route['traffic_model']=='base_speed'
assert len(route['variants']) <= 3
if route['variants']:
 assert route['variants'][0]['geojson'] == route['geojson']
for gap in route['gaps']:
 if gap['resolved']:
  assert any(f['properties']['from_ms']==gap['from_ms'] and f['properties']['uncertain']
             for f in route['geojson']['features'])
zone = dict(manual['points'][1], detected=False, radius_m=500, p_detect=.7,
            until=manual['points'][0]['at'])
weighted = dict(manual, profile='car', points=manual['points']+[zone])
result = req('/route/manual', weighted)
assert result['model']=='evidence' and len(result['anchors'])==2
assert result['traffic_model']=='base_speed'
assert result['miss_loss'] > 0
zone['p_detect'] = 1.01
req('/route/manual', weighted, expected=400)
zone['p_detect'] = 0
assert req('/route/manual', weighted)['miss_loss'] == 0
planned=req('/route/manual',manual)
assert planned['mode']=='manual' and len(planned['anchors'])==2
assert planned['traffic_model']=='base_speed'
assert planned['anchors'][0]['ts_ms']<planned['anchors'][1]['ts_ms']
assert planned['geojson']['features'][0]['properties']['inferred']
req('/route/manual',dict(manual,reason=''),expected=400)
req('/route/manual',dict(manual,points=[manual['points'][0]]*2),expected=400)
req('/route/manual',dict(manual,points=[
 manual['points'][0],{'lat':0,'lon':0,'at':'2026-10-14T00:30:00+03:00'},
]),expected=422)
assert any(entry['action']=='route.manual' for entry in req('/audit')['entries'])
assert len(req('/audit')['entries'])>=2
session=req('/login',{'role':'manager'});csrf=session['csrf'];req('/subjects/examples',expected=403)
expected_storage=os.environ.get('TRASSA_EXPECT_STORAGE')
if expected_storage:
 assert summary['storage_mode']==expected_storage,summary['storage_mode']
if summary['storage_mode']=='postgresql':
 assert summary['storage_run_id']>0
for source,filename in enumerate(('camera.sql','fuel.csv','airport.jsonl','store.jsonl','cell.jsonl','transit.csv'),1):
 with client.open(f'{BASE}/export/raw?source={source}',timeout=30) as out:
  assert out.status==200 and out.headers['Content-Disposition'].endswith(filename)
  raw=out.read().decode()
  if source in (3,4,5):
   assert all(isinstance(json.loads(line),dict) for line in raw.splitlines())
  else:
   assert raw.splitlines(),filename
print('PASS: API, roles, audit, date validation, map, observers, count, HMM, manual route and native exports',flush=True)
