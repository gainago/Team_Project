#!/usr/bin/env python3
"""Extract real POIs and area-weighted activity anchors from downloaded OSM XML."""
import argparse,json,xml.etree.ElementTree as ET
from pathlib import Path
parser=argparse.ArgumentParser();parser.add_argument('directory',type=Path);parser.add_argument('--output',type=Path,default=Path('data/places.json'));args=parser.parse_args()
seen=set();pois=[];homes=[];jobs=[]
for path in sorted(args.directory.glob('*.osm')):
 root=ET.parse(path).getroot();coords={int(n.attrib['id']):(float(n.attrib['lon']),float(n.attrib['lat'])) for n in root.findall('node')}
 for el in list(root.findall('node'))+list(root.findall('way')):
  key=el.tag+el.attrib['id']
  if key in seen:continue
  seen.add(key);tags={t.attrib['k']:t.attrib['v'] for t in el.findall('tag')}
  if el.tag=='node':points=[coords[int(el.attrib['id'])]]
  else:points=[coords[int(n.attrib['ref'])] for n in el.findall('nd') if int(n.attrib['ref']) in coords]
  if not points:continue
  lon=sum(p[0] for p in points)/len(points);lat=sum(p[1] for p in points)/len(points)
  kind='fuel' if tags.get('amenity')=='fuel' else 'store' if tags.get('shop') in ['supermarket','mall','convenience'] else 'transit' if tags.get('highway')=='bus_stop' or tags.get('public_transport')=='platform' or tags.get('railway')=='station' else 'airport' if tags.get('aeroway')=='terminal' else None
  if kind:pois.append({'id':key,'type':kind,'name':tags.get('name',{'fuel':'АЗС OSM','store':'Магазин OSM','transit':'Остановка OSM','airport':'Терминал Домодедово'}[kind]),'lon':lon,'lat':lat})
  building=tags.get('building')
  if building and len(points)>2:
   # Planar shoelace in local metres; area is an allocation weight, not a cadastral measurement.
   area=abs(sum(points[i][0]*points[i-1][1]-points[i-1][0]*points[i][1] for i in range(len(points))))*.5*111195*62500
   floors=float(tags.get('building:levels','1').replace(',','.')) if tags.get('building:levels','1').replace('.','').isdigit() else 1
   obj={'lon':lon,'lat':lat,'weight':max(30,min(area*min(floors,30),100000))}
   if building in ['apartments','residential','house','detached','dormitory']:homes.append(obj)
   elif building in ['commercial','office','retail','industrial','school','university','warehouse']:jobs.append(obj)
parser_output={'source':'OpenStreetMap API 0.6','license':'ODbL-1.0','pois':pois,'residential':homes,'employment':jobs};args.output.write_text(json.dumps(parser_output,ensure_ascii=False,separators=(',',':')));print(len(pois),'POIs,',len(homes),'residential buildings,',len(jobs),'employment anchors')
