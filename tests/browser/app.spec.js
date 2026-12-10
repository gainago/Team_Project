import {test,expect} from '@playwright/test';
test('flows, maps, role restrictions, route reconstruction and observer search',async({page})=>{
  const errors=[];page.on('pageerror',e=>errors.push(e.message));
  await page.goto('/');await expect(page.locator('#metric-observations')).not.toHaveText('—',{timeout:120000});
  await expect(page.locator('#result-people')).not.toHaveText('— человек',{timeout:120000});
  await expect(page.locator('.leaflet-container').first()).toBeVisible();
  await page.screenshot({path:'.cache/trassa-desktop.png',fullPage:true});
  await page.locator('[data-view="route"]').click();await expect(page.locator('#route-access')).toBeVisible();
  await page.selectOption('#role','operator');await expect(page.locator('#route-content')).toBeVisible();
  await expect(page.locator('#subject-example option')).not.toHaveCount(1);
  await page.selectOption('#subject-example','100001');await page.fill('#route-reason','Учебная проверка поведения субъекта');
  await page.locator('#route-form button[type=submit]').click();await expect(page.locator('#route-summary')).toContainText('100001',{timeout:120000});
  await page.screenshot({path:'.cache/trassa-route.png',fullPage:true});
  await page.selectOption('#route-mode','manual');
  await expect(page.locator('#route-form')).toBeHidden();
  const rows=page.locator('.manual-point');
  await rows.first().getByRole('button',{name:'Выбрать на карте'}).click();
  await page.locator('#route-map').click({position:{x:140,y:160}});
  await expect(rows.first().locator('[data-lat]')).not.toHaveValue('');
  const network=await (await page.request.get('/api/v1/map/edges')).json();
  const coordinates=network.features[0].geometry.coordinates;
  for(const [index,[lon,lat]] of [coordinates[0],coordinates.at(-1)].entries()){
    await rows.nth(index).locator('[data-lat]').fill(String(lat));
    await rows.nth(index).locator('[data-lon]').fill(String(lon));
    await rows.nth(index).locator('[data-at]').fill(index?'2026-10-14T00:15':'2026-10-13T23:59');
  }
  await page.fill('#manual-reason','Учебная проверка движения по заданным точкам');
  await page.getByRole('button',{name:'Построить путь'}).click();
  await expect(page.locator('#route-summary')).toContainText('По заданным точкам');
  await expect(page.locator('#route-timeline .timeline-point')).toHaveCount(2);
  await expect(page.locator('#location-controls')).toBeHidden();
  await page.screenshot({path:'.cache/trassa-manual-route.png',fullPage:true});
  await page.locator('[data-view="observers"]').click();await page.fill('#observer-search','CAM-');
  await expect(page.locator('.observer-card').first()).toBeVisible();await page.locator('.observer-card').first().click();await expect(page.locator('#observer-detail')).toBeVisible();
  await page.locator('#generate-top').click();await expect(page.locator('#generator')).toBeVisible();await expect(page.locator('#generator-role-note')).toBeVisible();
  await page.keyboard.press('Escape');await expect(page.locator('#generator')).toBeHidden();
  await page.locator('[data-view="quality"]').click();await expect(page.locator('#quality-access')).toBeVisible();
  await page.selectOption('#role','manager');await expect(page.locator('#quality-content')).toBeVisible();
  expect(errors).toEqual([]);
});
test('responsive layout and keyboard-accessible help',async({page})=>{
  await page.setViewportSize({width:390,height:844});await page.goto('/');await expect(page.locator('#metric-observations')).not.toHaveText('—',{timeout:120000});
  expect(await page.evaluate(()=>document.documentElement.scrollWidth<=window.innerWidth)).toBe(true);
  await page.screenshot({path:'.cache/trassa-mobile.png',fullPage:true});
  await page.locator('#open-help').click();await expect(page.locator('#help-dialog')).toBeVisible();await page.keyboard.press('Escape');await expect(page.locator('#help-dialog')).toBeHidden();
  await page.locator('#generate-top').click();await expect(page.locator('#generator')).toBeVisible();await page.screenshot({path:'.cache/trassa-generator.png',fullPage:true});await page.keyboard.press('Escape');
});
