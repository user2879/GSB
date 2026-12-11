import { readFile, writeFile } from 'node:fs/promises';

const source = 'dist-public/share/index.html';
const html = await readFile(source, 'utf8');
await writeFile('dist-public/index.html', html);
process.stdout.write('finalized public build at dist-public/index.html\n');
