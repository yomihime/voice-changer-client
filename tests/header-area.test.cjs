'use strict';
const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

test('Beatrice header keeps model details without claiming upstream permission', () => {
  const source = fs.readFileSync(path.join(__dirname, '../src/features/voice/HeaderArea.js'), 'utf8')
    .replace(/^import .*;\r?$/gm, '').replace(/^export .*;\r?$/gm, '');
  const currentSlotInfo = { slot_index: 0, name: 'Demo', voice_changer_type: 'Beatrice_v2', description: 'Model credits' };
  const jsx = (type, props) => type === 'TagIcon' ? props.label : props.children;
  const header = vm.runInNewContext(source + '\nHeaderArea();', {
    jsxRuntime: { jsx, jsxs: jsx, Fragment: 'Fragment' }, TagIcon: 'TagIcon',
    ReactRuntime: { useMemo: render => render() },
    useAppRoot: () => ({ currentSlotInfo }), useTranslation: () => ({ t: key => key })
  });
  const text = header.flat(Infinity).join(' ');
  assert.match(text, /Demo/);
  assert.match(text, /Beatrice_v2/);
  assert.match(text, /Model credits/);
  assert.doesNotMatch(text, /common\.copyright\.beatrice_lib_license|Project Beatrice/);
});
