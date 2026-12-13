import { chromium } from 'playwright';
import assert from 'node:assert/strict';
import { mkdir } from 'node:fs/promises';
await mkdir('.cache',{recursive:true});
const browser=await chromium.launch({executablePath:process.env.TRASSA_CHROMIUM,headless:true,args:['--no-sandbox']});
const page=await browser.newPage({viewport:{width:1440,height:1100},locale:'ru-RU'});
const errors=[];page.on('pageerror',e=>errors.push(e.message));page.setDefaultTimeout(120000);
try {
 await page.goto(process.env.TRASSA_BASE_URL || 'http://127.0.0.1:8080');
 await page.waitForFunction(()=>document.getElementById('metric-observations').textContent!=='—',null,{timeout:180000});
 await page.waitForFunction(()=>!document.getElementById('result-people').textContent.startsWith('—'));
 await page.screenshot({path:'.cache/trassa-desktop.png',fullPage:true});console.log('PASS: flow dashboard, data and screenshot');
 await page.click('[data-view="route"]');assert(await page.locator('#route-access').isVisible());
 await page.selectOption('#role','operator');await page.waitForFunction(()=>document.querySelectorAll('#subject-example option').length>1);
 await page.selectOption('#subject-example','100001');await page.fill('#route-reason','Учебная проверка поведения субъекта');await page.click('#route-form button[type=submit]');
 await page.waitForFunction(()=>document.getElementById('route-summary').textContent.includes('100001'));
 await page.screenshot({path:'.cache/trassa-route.png',fullPage:true});console.log('PASS: role restriction, subject examples and reconstructed route');
 await page.click('#locate-button');await page.waitForFunction(()=>!document.getElementById('locate-button').disabled);
 await page.click('[data-view="observers"]');await page.fill('#observer-search','CAM-');await page.locator('.observer-card').first().click();assert(await page.locator('#observer-detail').isVisible());console.log('PASS: observer search, registry and detail');
 await page.click('#generate-top');assert(await page.locator('#generator-role-note').isVisible());await page.keyboard.press('Escape');assert(!await page.locator('#generator').isVisible());
 await page.selectOption('#role','manager');await page.click('#generate-top');assert(!await page.locator('#generator-role-note').isVisible());await page.click('[data-scenario="airport"]');await page.screenshot({path:'.cache/trassa-generator.png',fullPage:true});await page.keyboard.press('Escape');
 await page.setViewportSize({width:390,height:844});await page.click('[data-view="flow"]');await page.waitForTimeout(500);
 assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth),'Horizontal overflow on mobile');await page.screenshot({path:'.cache/trassa-mobile.png',fullPage:true});
 await page.click('#open-help');assert(await page.locator('#help-dialog').isVisible());await page.keyboard.press('Escape');console.log('PASS: generator, mobile layout and keyboard dialogs');
 assert.deepEqual(errors,[]);console.log('PASS: no JavaScript errors');
} finally {await browser.close();}
