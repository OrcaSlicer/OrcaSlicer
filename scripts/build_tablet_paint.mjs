// Bundle the maintained PaintMesh snapshot with installed dependencies only.
// No dev server, package installation, telemetry or network operation is started.
import {fileURLToPath, pathToFileURL} from 'node:url';
import {dirname, resolve, join, relative} from 'node:path';
import {createRequire} from 'node:module';
import {readdir, writeFile} from 'node:fs/promises';
const project = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const root = join(project, 'resources/web/tablet-paint');
const deps = resolve(process.argv[2] || join(root, 'node_modules'));
const require = createRequire(join(deps, '__porca_build__.js'));
const {build} = await import(pathToFileURL(require.resolve('vite')));
const {default:vue} = await import(pathToFileURL(require.resolve('@vitejs/plugin-vue')));
const alias = Object.fromEntries(['vue', 'three', 'three-mesh-bvh', 'fflate', 'meshoptimizer', 'lucide'].map(name => [name, join(deps, name)]));
alias.vue = require.resolve('vue/dist/vue.runtime.esm-bundler.js');
for (const name of ['camera', 'space', 'three', 'printers']) alias['@strata/core/' + name] = join(root, 'vendor/strata-core', name, 'index.ts');
alias['@strata/core/history'] = join(root, 'vendor/strata-core/history.ts');
await build({
  configFile:false, root, base:'./', plugins:[vue({template:{compilerOptions:{isCustomElement: tag => tag === 'strata-icon'}}})],
  resolve:{alias:{'meshoptimizer/simplifier':require.resolve('meshoptimizer/simplifier'), ...alias}}, publicDir:false,
  build:{target:'es2022', outDir:'compiled', emptyOutDir:true, minify:true, cssCodeSplit:false,
    rollupOptions:{input:join(root,'main.ts'), output:{entryFileNames:'editor.js', chunkFileNames:'[name]-[hash].js', assetFileNames:asset => asset.names?.some(n => n.endsWith('.css')) ? 'editor.css' : '[name]-[hash][extname]'}}},
});
async function files(directory) {
  const out=[];
  for (const item of await readdir(directory,{withFileTypes:true})) {
    const path=join(directory,item.name);
    if(item.isDirectory()) out.push(...await files(path)); else out.push(relative(root,path).replaceAll('\\','/'));
  }
  return out;
}
await writeFile(join(root,'assets.json'),JSON.stringify(['index.html',...await files(join(root,'compiled'))].sort(),null,2)+'\n');
