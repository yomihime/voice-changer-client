'use strict';
const fs = require('node:fs');
const path = require('node:path');
const { spawnSync } = require('node:child_process');
const assets = require('./assets.json');

function validateAsset(file) {
  const entry = fs.lstatSync(file);
  if (entry.isSymbolicLink() || /^(?:AGENTS(?:\.override)?\.md|\.agent-workspace|\.kagent)$/i.test(path.basename(file))) {
    throw new Error('Refusing private or linked frontend asset: ' + file);
  }
  if (entry.isDirectory()) {
    for (const name of fs.readdirSync(file)) validateAsset(path.join(file, name));
  }
}

function build(destination = path.join(__dirname, 'dist')) {
  const target = path.resolve(destination);
  if (target !== path.join(__dirname, 'dist')) throw new Error('Build output must be frontend/dist');
  for (const name of [...Object.keys(assets.directories), ...assets.files]) validateAsset(path.join(__dirname, name));
  for (const folder of Object.keys(assets.directories)) {
    for (const name of fs.readdirSync(path.join(__dirname, folder), { recursive: true })) {
      if (!name.endsWith('.js')) continue;
      const result = spawnSync(process.execPath, ['--check', path.join(__dirname, folder, name)], { encoding: 'utf8' });
      if (result.status !== 0) throw new Error(result.stderr);
    }
  }
  if (fs.existsSync(target) && fs.realpathSync(target) !== target) throw new Error('Refusing linked output directory');
  fs.rmSync(target, { recursive: true, force: true });
  fs.mkdirSync(target, { recursive: true });
  for (const [source, destination] of Object.entries(assets.directories)) {
    fs.cpSync(path.join(__dirname, source), path.join(target, destination), { recursive: true });
  }
  for (const name of assets.files) fs.copyFileSync(path.join(__dirname, name), path.join(target, name));
  console.log(`Frontend built: ${target}`);
  return target;
}
if (require.main === module) build();
module.exports = { build };
