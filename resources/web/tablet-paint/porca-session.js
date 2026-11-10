import {parseTree, encodeTree} from './paint-model.js';

const MAX_NODES = 1000000;
const MAX_FACES = 250000;
const MAX_DEPTH = 16;
const MAX_BODY = 16 * 1024 * 1024;
const fullChildren = [[0, '01', '02'], ['01', 1, '12'], ['12', 2, '02'], ['01', '12', '02']];
const permutationCache = new Map();
function childMapping(permutation) {
    const key = permutation.join('');
    if (!permutationCache.has(key)) {
        const symbol = value => typeof value === 'number' ? permutation[value] : [...value].map(n => permutation[Number(n)]).sort().join('');
        permutationCache.set(key, fullChildren.map(child => {
            const vertices = child.map(symbol);
            const native = fullChildren.findIndex(candidate => vertices.every(v => candidate.includes(v)));
            return {native, permutation: vertices.map(v => fullChildren[native].indexOf(v))};
        }));
    }
    return permutationCache.get(key);
}
const fail = message => { throw new Error(message); };
const slot = (value, count) => Number.isInteger(value) && value >= 0 && value <= count;

// PaintMesh edits triangles. Expose the native paint leaves as temporary editor
// facets, then graft edits back into their original trees. The native mesh is
// never replaced, and untouched facets retain their exact original streams.
export class PorcaPaintBridge {
    constructor(scene) {
        if (scene?.version !== 1 || !Array.isArray(scene.colors) || !scene.colors.length || scene.colors.length > 32 ||
            !scene.colors.every(c => /^#[\da-f]{6}$/i.test(c)) || !Array.isArray(scene.parts) || !scene.parts.length)
            fail('This model cannot be opened for painting. Start a new session in Porca.');
        this.scene = scene;
        this.parts = [];
        this.meshes = [];
        const budget = {left: MAX_NODES};
        let faces = 0, leaves = 0;
        const ids = new Set();
        for (const part of scene.parts) {
            if (!Number.isSafeInteger(part.id) || ids.has(part.id) || !slot(part.base, scene.colors.length) ||
                !Array.isArray(part.vertices) || !Array.isArray(part.faces) || !Array.isArray(part.trees) ||
                part.faces.length !== part.trees.length || (faces += part.faces.length) > MAX_FACES ||
                part.vertices.length > MAX_FACES * 3 || (part.normalSign !== undefined && ![1, -1].includes(part.normalSign)))
                fail('This model contains unsupported painting data.');
            ids.add(part.id);
            for (const v of part.vertices)
                if (!Array.isArray(v) || v.length !== 3 || !v.every(n => Number.isFinite(n) && Number.isFinite(Math.fround(n))))
                    fail('This model contains invalid coordinates.');
            const positions = [], indices = [], paintRaw = [], mapping = [], roots = [], vertexMap = new Map();
            const base = part.base || 1;
            const mirrored = part.normalSign === -1;
            const vertex = v => {
                const point = v.map(Math.fround), key = point.join(',');
                if (!vertexMap.has(key)) { vertexMap.set(key, positions.length / 3); positions.push(...point); }
                return vertexMap.get(key);
            };
            for (let face = 0; face < part.faces.length; face++) {
                const f = part.faces[face];
                if (!Array.isArray(f) || f.length !== 3 || !f.every(i => Number.isInteger(i) && i >= 0 && i < part.vertices.length))
                    fail('This model contains an invalid triangle.');
                const root = parseTree(part.trees[face], f.map(i => part.vertices[i].map(Math.fround)), scene.colors.length, budget);
                roots.push(root);
                const visit = node => {
                    if (node.children) { node.children.forEach(visit); return; }
                    if (++leaves > MAX_FACES) fail('The existing painting is too detailed for this iPad editor. Simplify a copy in Porca first.');
                    const vertices = mirrored ? [node.v[0], node.v[2], node.v[1]] : node.v;
                    indices.push(...vertices.map(vertex));
                    paintRaw.push(encodeTree({state: node.state || base}).split('').reverse().join('').toUpperCase());
                    mapping.push(node);
                };
                visit(root);
            }
            this.parts.push({part, roots, mapping, base, mirrored});
            this.meshes.push({name: part.name || 'Model', positions: new Float32Array(positions), indices: new Uint32Array(indices), paintRaw});
        }
    }
    base(mesh) { return this.parts[mesh].base; }
    maxDepth(mesh, triangle) { return MAX_DEPTH - this.parts[mesh].mapping[triangle].depth; }
    // PaintMesh's zero means "base". Resolve it per volume rather than assuming
    // every volume uses filament 1. Keep stored nodes immutable for local undo.
    /** @returns {import('./vendor/paintmesh/core/types.ts').PaintState} */
    resolveBase(mesh, state) {
        const base = this.base(mesh);
        const visit = node => node.kind === 'leaf' ? {kind: 'leaf', slot: node.slot || base} :
            {kind: 'split', children: node.children.map(visit)};
        if (state?.kind === 'adaptive') return {kind: 'adaptive', tree: visit(state.tree)};
        return state?.kind === 'whole' ? {kind: 'whole', slot: state.slot || base} : {kind: 'whole', slot: base};
    }
    /** @param {(mesh: number, triangle: number) => import('./vendor/paintmesh/core/types.ts').PaintState | null} readState */
    payload(readState) {
        const budget = {left: MAX_NODES};
        const count = this.scene.colors.length;
        const parts = this.parts.map(({part, roots, mapping, base, mirrored}, mesh) => {
            const edits = new Map();
            const convert = (paint, depth, permutation) => {
                if (depth > MAX_DEPTH || --budget.left < 0) fail('This painting is too detailed. Undo the last change and try again.');
                if (paint?.kind === 'leaf') {
                    if (!slot(paint.slot, count)) fail('A painted filament is unavailable in Porca.');
                    return {state: paint.slot};
                }
                if (paint?.kind !== 'split' || !Array.isArray(paint.children) || paint.children.length !== 4)
                    fail('This painting contains an unsupported triangle split.');
                const children = new Array(4);
                childMapping(permutation).forEach((mapping, renderChild) => {
                    children[mapping.native] = convert(paint.children[renderChild], depth + 1, mapping.permutation);
                });
                return {count: 3, side: 0, children};
            };
            mapping.forEach((node, tri) => {
                const state = readState(mesh, tri);
                if (state?.kind === 'whole' && state.slot === (node.state || base)) return;
                if (state?.kind === 'adaptive') edits.set(node, convert(state.tree, node.depth, mirrored ? [0, 2, 1] : [0, 1, 2]));
                else if (state === null || state?.kind === 'whole') {
                    const value = state?.slot || 0;
                    if (!slot(value, count)) fail('A painted filament is unavailable in Porca.');
                    edits.set(node, {state: value});
                } else fail('This painting cannot be sent to Porca. Save your draft and start a new session.');
            });
            const graft = (node, depth = 0) => {
                if (edits.has(node)) {
                    const edit = edits.get(node);
                    if (!edit.children && --budget.left < 0) fail('This painting is too detailed. Undo the last change and try again.');
                    return edit;
                }
                if (depth > MAX_DEPTH || --budget.left < 0) fail('This painting is too detailed. Undo the last change and try again.');
                if (!node.children) return node;
                const children = node.children.map(child => graft(child, depth + 1));
                return children.every((child, i) => child === node.children[i]) ? node : {...node, children};
            };
            return {id: part.id, trees: roots.map((root, face) => {
                const next = graft(root);
                return next === root ? part.trees[face] : encodeTree(next);
            })};
        });
        const body = JSON.stringify({version: 1, parts});
        if (new TextEncoder().encode(body).length > MAX_BODY) fail('This painting is too large to send. Undo some detail and try again.');
        return body;
    }
    matches(document) {
        return document.meshes.length === this.meshes.length && document.meshes.every((mesh, i) => {
            const original = this.meshes[i];
            return mesh.positions.length === original.positions.length && mesh.indices.length === original.indices.length &&
                mesh.positions.every((n, j) => n === original.positions[j]) && mesh.indices.every((n, j) => n === original.indices[j]);
        });
    }
}

export class PorcaConnection {
    constructor(base = new URL('./', location.href), transport = fetch) { this.base = base; this.fetch = (url, options) => transport.call(globalThis, url, options); }
    async request(route, options = {}) {
        const response = await this.fetch(new URL(route, this.base), {...options, cache: 'no-store', signal: AbortSignal.timeout(20000)});
        const data = await response.json();
        if (!response.ok) throw new Error(data.message || 'Porca could not receive this painting.');
        return data;
    }
    scene() { return this.request('scene'); }
    status() { return this.request('status'); }
    submit(body) { return this.request('apply', {method: 'POST', headers: {'Content-Type': 'application/json'}, body}); }
}
