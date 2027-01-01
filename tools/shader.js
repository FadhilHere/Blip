// Compiles native/montage.hlsl into native/montage_shader.h. Only needed after a change of it: node tools/shader.js
// Takes fxc.exe of the newest Windows SDK.
const fs = require('fs'), path = require('path'), os = require('os'), { execFileSync } = require('child_process');
const kits = 'C:/Program Files (x86)/Windows Kits/10/bin', root = path.join(__dirname, '..');
const fxc = fs.readdirSync(kits).sort().reverse().map(v => `${kits}/${v}/x64/fxc.exe`).find(f => fs.existsSync(f));
const folder = fs.mkdtempSync(path.join(os.tmpdir(), 'shader'));
let out = '// Made from montage.hlsl by tools/shader.js.\n';
for (const [name, target] of [['corner', 'vs_4_0'], ['light', 'ps_4_0'], ['color', 'ps_4_0']]) {
    const file = path.join(folder, name);
    execFileSync(fxc, ['/nologo', '/O3', '/T', target, '/E', name, '/Fo', file, path.join(root, 'native/montage.hlsl')]);
    const code = fs.readFileSync(file);
    out += `static const DWORD shader_${name}[] = {\n`;
    let line = '   ';
    for (let i = 0; i < code.length; i += 4) {
        const word = ` 0x${code.readUInt32LE(i).toString(16)},`;
        if (line.length + word.length > 130) { out += line + '\n'; line = '   '; }
        line += word;
    }
    out += line + '\n};\n';
}
fs.writeFileSync(path.join(root, 'native/montage_shader.h'), out);
fs.rmSync(folder, { recursive: true });
