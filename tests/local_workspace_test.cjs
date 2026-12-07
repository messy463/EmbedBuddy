// Run against a local development instance, e.g. node tests/local_workspace_test.cjs 18089
const assert = require('node:assert/strict');
const fs = require('node:fs/promises');
const path = require('node:path');
const base = 'http://127.0.0.1:' + (process.argv[2] || '18089');
async function request(route, body, status = 200) {
  const res = await fetch(base + '/api/fs/' + route, body ? {
    method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body)
  } : {});
  const data = await res.json();
  assert.equal(res.status, status, route + ' ' + JSON.stringify(data));
  return data;
}
(async () => {
  const output = path.resolve(__dirname, '../output');
  await fs.mkdir(output, { recursive: true });
  const parent = await fs.mkdtemp(path.join(output, 'mwb-local-'));
  try {
    for (const template of ['empty', 'arduino', 'stm32']) {
      const args = { root: parent, name: '中文工程-' + template, template };
      const project = await request('project', args, 201);
      const root = project.path;
      await request('project', args, 409);
      if (template !== 'empty') assert.ok((await fs.readFile(path.join(root,project.entry),'utf8')).length > 10);
      else assert.deepEqual(await fs.readdir(root), []);
      if (template === 'stm32') assert.ok((await fs.readFile(path.join(root,'Keil','MiniEmbedBuddy.uvprojx'),'utf8')).includes('STM32F103'));
      const file = path.join(root, '驱动.c');
      await request('write', { root, path: file, create_only: true, content: 'initial' });
      await request('write', { root, path: file, create_only: true, content: '' }, 409);
      const read = () => request('read?path=' + encodeURIComponent(file));
      const old = await read();
      assert.equal(old.content, 'initial');
      assert.ok(old.revision);
      await fs.writeFile(file, 'edited externally');
      await request('write', { root, path: file, revision: old.revision, content: 'lost' }, 409);
      const next = await read();
      await request('write', { root, path: file, revision: next.revision, content: '已保存\r\n' });
      assert.equal(await fs.readFile(file,'utf8'), '已保存\r\n');
      const dir = path.join(root, '驱动');
      await request('mkdir', { root, path: dir });
      const dest = path.join(dir, 'app.c');
      await request('rename', { root, from: file, to: dest });
      const removed = await request('delete', { root, path: dest });
      assert.equal(await fs.readFile(removed.trash, 'utf8'), '已保存\r\n');
      await request('write', { root, path: path.join(parent, 'wrong.c'), content: '' }, 403);
    }
    await request('project', { root: parent, name: '../outside', template: 'empty' }, 400);
    const parallel = await Promise.all([1, 2].map(() =>
      fetch(base + '/api/fs/project', { method: 'POST', headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ root: parent, name: 'race', template: 'empty' }) }).then(r => r.status)
    ));
    assert.deepEqual(parallel.sort(), [201, 409]);
    const binary = path.join(parent, 'sample.bin'), encoded = path.join(parent, 'ansi.c');
    await fs.writeFile(binary, Buffer.from([0x41, 0]));
    await fs.writeFile(encoded, Buffer.from([0xff, 0xfe]));
    assert.equal((await request('read?path=' + encodeURIComponent(binary))).binary, true);
    assert.equal((await request('read?path=' + encodeURIComponent(encoded))).encoding_error, true);
    console.log('Passed: three templates, Unicode directories, disk read/write, conflicts, collisions, rename, trash and containment.');
  } finally { await fs.rm(parent, { recursive: true, force: true }); }
})().catch(e => { console.error(e); process.exitCode = 1; });
