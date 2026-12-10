import {test,expect} from '@playwright/test';

test('planner edits a scenario and recalculates the presentation',async({page})=>{
  const url=process.env.ROSL_PLANNER_URL;
  test.skip(!url,'Set ROSL_PLANNER_URL to run the planner browser test');
  await page.goto(url);
  await expect(page.locator('#status')).toHaveText('Оптимум доказан',{timeout:35000});
  await expect(page.locator('#scenario-name')).toHaveText('Производственный цех');
  await expect(page.locator('.schedule-row')).toHaveCount(3);
  await expect(page.locator('#completed')).toHaveText('9 / 9');
  await page.getByRole('button',{name:'Рейтинг',exact:true}).click();
  await expect(page.locator('#rating')).toHaveText('29');
  await page.screenshot({path:'.cache/order-planner-workshop.png',fullPage:true});
  const download=page.waitForEvent('download');
  await page.getByRole('button',{name:'Скачать расчёт'}).click();
  expect((await download).suggestedFilename()).toBe('rosl-plan.json');

  await page.getByRole('button',{name:'Редактор сценария'}).click();
  await expect(page.getByRole('heading',{name:'Редактор сценария'})).toBeVisible();
  await page.getByRole('button',{name:/Строительная площадка/}).click();
  await page.getByLabel('Начальный баланс').fill('10000');
  await page.getByRole('button',{name:'Заказы',exact:true}).click();
  await page.getByRole('button',{name:'Добавить заказ'}).click();
  await page.getByLabel('Название заказа').last().fill('Дополнительный осмотр');
  await page.getByLabel('Стоимость заказа').last().fill('200');
  await page.screenshot({path:'.cache/order-planner-editor.png',fullPage:true});
  await page.getByRole('button',{name:'Импорт / JSON'}).click();
  await expect(page.getByLabel('Сценарий JSON')).toHaveValue(/Дополнительный осмотр/);
  await page.getByLabel('Закрыть',{exact:true}).click();
  await page.getByRole('button',{name:'Рассчитать планы'}).click();
  await expect(page.locator('#status')).toHaveText('Оптимум доказан',{timeout:35000});
  await expect(page.locator('#scenario-name')).toHaveText('Строительная площадка');
  await expect(page.locator('#completed')).toHaveText('3 / 3');
  await expect(page.locator('#revenue')).toHaveText(/20\s700/);
  await page.setViewportSize({width:390,height:844});
  expect(await page.evaluate(()=>document.documentElement.scrollWidth<=window.innerWidth)).toBe(true);
});
