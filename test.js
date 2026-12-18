// Test runner for fun-lang. Run with: npm test
//
// 1. Every examples/NAME.fun is run and its output compared with examples/NAME.out.
//    Examples whose name starts with "error-" must fail (exit code 1); the rest must succeed.
// 2. Every complete program in README.md (a code block that defines "main" and has no "..."
//    placeholders, written on their own as in "= ... ;", outside the TODO section) must run without errors.

const fs = require('fs');
const os = require('os');
const path = require('path');
const {spawnSync} = require('child_process');

const root = __dirname;

const run = file => {
    const result = spawnSync(process.execPath, [path.join(root, 'main.js'), file], {encoding: 'utf8'});
    return {status: result.status, output: (result.stdout + result.stderr).replace(/\r\n/g, '\n')};
}

let passed = 0;
let failed = 0;

const report = (name, problem, output) => {
    if (problem) {
        failed++;
        console.log(`FAIL ${name}: ${problem}`);
        if (output !== undefined)
            console.log(output.replace(/^/gm, '     | '));
    } else {
        passed++;
        console.log(`ok   ${name}`);
    }
}

// 1. Examples with expected output
const examplesDir = path.join(root, 'examples');
for (const file of fs.readdirSync(examplesDir).filter(f => f.endsWith('.fun')).sort()) {
    const name = file.slice(0, -'.fun'.length);
    const expectedFile = path.join(examplesDir, name + '.out');
    const {status, output} = run(path.join(examplesDir, file));
    const expectedStatus = name.startsWith('error-') ? 1 : 0;

    if (!fs.existsSync(expectedFile)) {
        report(`examples/${file}`, `missing ${name}.out`, output);
    } else if (status !== expectedStatus) {
        report(`examples/${file}`, `exit code ${status}, expected ${expectedStatus}`, output);
    } else {
        const expected = fs.readFileSync(expectedFile, 'utf8').replace(/\r\n/g, '\n');
        report(`examples/${file}`, output === expected ? null : 'output differs from expected', output);
    }
}

// 2. Programs in the README
const readme = fs.readFileSync(path.join(root, 'README.md'), 'utf8').replace(/\r\n/g, '\n').split('\n## TODO')[0];
const blocks = [...readme.matchAll(/```[^\n]*\n([\s\S]*?)```/g)].map(m => m[1]);
const programs = blocks.filter(code => /^main\s*=/m.test(code) && !/(^|\s)\.\.\.(\s|$)/m.test(code));

const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), 'fun-lang-test-'));
programs.forEach((code, i) => {
    const file = path.join(tmpDir, `readme-${i + 1}.fun`);
    fs.writeFileSync(file, code);
    const {status, output} = run(file);
    const firstLine = code.trim().split('\n')[0];
    const ok = status === 0 && !output.includes('[ERROR]');
    report(`README program ${i + 1} (${firstLine})`, ok ? null : `exit code ${status}`, output);
});
fs.rmSync(tmpDir, {recursive: true, force: true});

console.log(`\n${passed} passed, ${failed} failed`);
process.exitCode = failed > 0 ? 1 : 0;
