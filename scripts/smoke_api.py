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
assert len(req('/observers')['observers'])>0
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
assert route['entity_id']==entity
planned=req('/route/manual',manual)
assert planned['mode']=='manual' and len(planned['anchors'])==2
assert planned['anchors'][0]['ts_ms']<planned['anchors'][1]['ts_ms']
assert planned['geojson']['features'][0]['properties']['inferred']
req('/route/manual',dict(manual,reason=''),expected=400)
req('/route/manual',dict(manual,points=[manual['points'][0]]*2),expected=400)
req('/route/manual',dict(manual,points=[
 manual['points'][0],{'lat':0,'lon':0,'at':'2026-10-14T00:30:00+03:00'},
]),expected=422)
weighted_points=[
 dict(point,source='camera',confidence=1,accuracy_m=12) for point in manual['points']
]
weighted_points.append({
 'lat':0,'lon':0,'at':'2026-10-14T00:05:00+03:00',
 'source':'cell','confidence':0.15,'accuracy_m':300,
})
weighted=dict(manual,profile='car',points=weighted_points)
evidence=req('/route/manual',weighted)
assert evidence['model']=='evidence' and evidence['profile']=='car'
assert [point['used'] for point in evidence['anchors']]==[True,False,True]
assert evidence['anchors'][1]['source']=='cell' and evidence['anchors'][1]['reason']
assert evidence['geojson']['features'][0]['properties']['mode']=='car'
assert evidence['variants'][0]['geojson']==evidence['geojson']
assert [variant['score'] for variant in evidence['variants']]==sorted(
 variant['score'] for variant in evidence['variants']
)
required_points=[*weighted_points[:-1],dict(weighted_points[-1],confidence=1)]
req('/route/manual',dict(weighted,points=required_points),expected=422)
req('/route/manual',dict(weighted,profile='other'),expected=400)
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
print('PASS: API, roles, audit, map, observers, count, HMM, manual and weighted routes, native exports',flush=True)
