#!/usr/bin/env python3
"""HTTP acceptance checks against a running local C++ server."""
import json,time,urllib.request,http.cookiejar
BASE='http://127.0.0.1:8080/api/v1'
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
assert len(req('/map/edges')['features'])>0
assert len(req('/observers')['observers'])>0
req('/subjects/examples',expected=403)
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
assert len(req('/audit')['entries'])>=2
session=req('/login',{'role':'manager'});csrf=session['csrf'];req('/subjects/examples',expected=403)
print('PASS: API, roles, audit, date validation, map, observers, count, HMM',flush=True)
