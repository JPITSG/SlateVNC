// Bundle the viewer in the build tree. The server never reads files from disk.
import { build } from 'esbuild';
import { readFileSync, writeFileSync, mkdirSync } from 'node:fs';

const read = path => readFileSync(path, 'utf8');
const version = process.argv[2];
const lib = 'node_modules/@novnc/novnc/';
const source = JSON.parse(read(lib + 'package.json')).version;
const { outputFiles } = await build({
    entryPoints: ['viewer.js'], bundle: true, minify: true, format: 'esm',
    legalComments: 'inline', write: false,
});
const notices = [
    'noVNC ' + source + ' — unmodified source and license notices',
    'https://registry.npmjs.org/@novnc/novnc/-/novnc-' + source + '.tgz',
    ...['LICENSE.txt', 'docs/LICENSE.MPL-2.0', 'vendor/pako/LICENSE'].map(path => read(lib + path)),
    read(lib + 'core/crypto/des.js').split('*/')[0] + '*/',
].join('\n\n');
const assets = [
    ['index.html', 'text/html', read('index.html').replaceAll('@VERSION@', version)],
    ['viewer.css', 'text/css', read('viewer.css')],
    ['viewer.js', 'text/javascript', outputFiles[0].contents],
    ['notices.txt', 'text/plain', notices],
];

mkdirSync('public', { recursive: true });
let cpp = '#include "web.hpp"\nnamespace slate::web {\n';
for (const [i, [name, , data]] of assets.entries()) {
    writeFileSync('public/' + name, data);
    const bytes = Buffer.from(data);
    cpp += 'static constexpr Byte data' + i + '[] = {\n';
    for (let j = 0; j < bytes.length; j += 32)
        cpp += bytes.subarray(j, j + 32).join(',') + ',\n';
    cpp += '};\n';
}
cpp += 'Asset asset(std::string_view path) {\n';
for (const [i, [name, type]] of assets.entries())
    cpp += '    if (path == "/' + name + '") return {"' + type + '", data' + i + '};\n';
writeFileSync('assets.cpp', cpp + '    return {};\n}\n}\n');
