// Lightweight Dual Kawase live backdrop blur Clutter.Effect for GNOME Shell 48-51.
// Runs a 3-pass downsample (1/2 -> 1/4 -> 1/8) + 2-pass upsample + 1 fused output pass
// with brightness, matte tint, 1-LSB dithering, and anti-aliased SDF rounded corners.
// Dramatically faster than Shell.BlurEffect's full-res Gaussian blur on Intel/AMD iGPUs.

import Clutter from 'gi://Clutter';
import Cogl from 'gi://Cogl';
import GObject from 'gi://GObject';

const blitFramebuffer = Cogl.Framebuffer.prototype.blit
    ? (src, ...args) => src.blit(...args)
    : Cogl.blit_framebuffer;

const DOWNSAMPLE_DECL = `
uniform float hp_x;
uniform float hp_y;
`;

const DOWNSAMPLE_CODE = `
vec2 uv = cogl_tex_coord_in[0].xy;
vec2 hp = vec2(hp_x, hp_y);
vec4 s = texture2D(cogl_sampler0, uv) * 4.0;
s += texture2D(cogl_sampler0, uv - hp * 2.0);
s += texture2D(cogl_sampler0, uv + hp * 2.0);
s += texture2D(cogl_sampler0, uv + vec2(hp.x, -hp.y) * 2.0);
s += texture2D(cogl_sampler0, uv - vec2(hp.x, -hp.y) * 2.0);
cogl_color_out = s * 0.125;
`;

const UPSAMPLE_DECL = `
uniform float hp_x;
uniform float hp_y;
`;

const UPSAMPLE_CODE = `
vec2 uv = cogl_tex_coord_in[0].xy;
vec2 hp = vec2(hp_x, hp_y);
vec4 s = texture2D(cogl_sampler0, uv - hp);
s += texture2D(cogl_sampler0, uv + hp);
s += texture2D(cogl_sampler0, uv + vec2(hp.x, -hp.y));
s += texture2D(cogl_sampler0, uv - vec2(hp.x, -hp.y));
cogl_color_out = s * 0.25;
`;

const OUTPUT_DECL = `
uniform float hp_x;
uniform float hp_y;
uniform float brightness;
uniform float tint_r;
uniform float tint_g;
uniform float tint_b;
uniform float tint_a;
uniform float out_w;
uniform float out_h;
uniform float corner_r;
float purr_dither(vec2 p) {
    vec3 h = fract(floor(p.xyx) * 0.1031);
    h += dot(h, h.yzx + 33.33);
    return fract((h.x + h.y) * h.z) - 0.5;
}
`;

const OUTPUT_CODE = `
vec2 uv = cogl_tex_coord_in[0].xy;
vec2 hp = vec2(hp_x, hp_y);
vec4 s = texture2D(cogl_sampler0, uv - hp);
s += texture2D(cogl_sampler0, uv + hp);
s += texture2D(cogl_sampler0, uv + vec2(hp.x, -hp.y));
s += texture2D(cogl_sampler0, uv - vec2(hp.x, -hp.y));
vec4 c = s * 0.25;
c.rgb *= brightness;
c.rgb = mix(c.rgb, vec3(tint_r, tint_g, tint_b), tint_a);
vec2 pos = uv * vec2(out_w, out_h);
c.rgb += purr_dither(pos) * (1.5 / 255.0);
float mask = 1.0;
if (corner_r > 0.5) {
    vec2 sz = max(vec2(out_w, out_h), vec2(1.0));
    vec2 q = abs(pos - sz * 0.5) - sz * 0.5 + vec2(corner_r);
    float d = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - corner_r;
    mask = 1.0 - smoothstep(-0.75, 0.75, d);
}
float a = cogl_color_in.a * mask;
cogl_color_out = vec4(c.rgb * a, a);
`;

const snippetCache = new Map();
function getSnippet(key, decl, code) {
    let sn = snippetCache.get(key);
    if (!sn) {
        sn = Cogl.Snippet.new(Cogl.SnippetHook.FRAGMENT, decl, null);
        sn.set_replace(code);
        snippetCache.set(key, sn);
    }
    return sn;
}

function makeTarget(ctx, w, h) {
    const tex = Cogl.Texture2D.new_with_size(ctx, w, h);
    tex.set_components(Cogl.TextureComponents.RGBA);
    tex.allocate();
    const fb = Cogl.Offscreen.new_with_texture(tex);
    fb.allocate();
    const layerPipe = Cogl.Pipeline.new(ctx);
    layerPipe.set_layer_texture(0, tex);
    return { tex, fb, layerPipe, w, h };
}

function makePassPipe(ctx, srcTex, key, decl, code) {
    const p = Cogl.Pipeline.new(ctx);
    p.set_layer_texture(0, srcTex);
    p.set_layer_filters(0, Cogl.PipelineFilter.LINEAR, Cogl.PipelineFilter.LINEAR);
    p.set_layer_wrap_mode(0, Cogl.PipelineWrapMode.CLAMP_TO_EDGE);
    p.add_snippet(getSnippet(key, decl, code));
    return p;
}

function setF(p, name, v) {
    const loc = p.get_uniform_location(name);
    if (loc >= 0)
        p.set_uniform_1f(loc, v);
}

const sharedBox = new Clutter.ActorBox();
const sharedColor = new Cogl.Color();

function drawRect(pipeNode, x, y, w, h) {
    sharedBox.init(x, y, x + w, y + h);
    pipeNode.add_rectangle(sharedBox);
}

function addPass(parent, target, pipe, w, h, name) {
    target.fb.set_viewport(0, 0, target.w, target.h);
    target.fb.orthographic(0, 0, target.w, target.h, -1, 1);
    const ln = Clutter.LayerNode.new_to_framebuffer(target.fb, target.layerPipe);
    ln.set_name(name);
    parent.add_child(ln);
    const pn = new Clutter.PipelineNode(pipe);
    drawRect(pn, 0, 0, target.w, target.h);
    ln.add_child(pn);
}

function actorFbRect(actor, fb) {
    const m = fb.get_modelview_matrix()
        .multiply(fb.get_projection_matrix())
        .to_float();
    const vx = fb.get_viewport_x();
    const vy = fb.get_viewport_y();
    const vw = fb.get_viewport_width();
    const vh = fb.get_viewport_height();
    const aw = actor.width;
    const ah = actor.height;
    let minX = Infinity, minY = Infinity, maxX = -Infinity, maxY = -Infinity;
    for (const [cx, cy] of [[0, 0], [aw, 0], [0, ah], [aw, ah]]) {
        const w = cx * m[3] + cy * m[7] + m[15];
        if (!Number.isFinite(w) || Math.abs(w) < 1e-6)
            return null;
        const sx = vx + ((cx * m[0] + cy * m[4] + m[12]) / w + 1) * vw * 0.5;
        const sy = vy + (1 - (cx * m[1] + cy * m[5] + m[13]) / w) * vh * 0.5;
        if (sx < minX) minX = sx;
        if (sy < minY) minY = sy;
        if (sx > maxX) maxX = sx;
        if (sy > maxY) maxY = sy;
    }
    const sx0 = Math.max(0, Math.floor(minX));
    const sy0 = Math.max(0, Math.floor(minY));
    const sx1 = Math.min(fb.get_width(), Math.ceil(maxX));
    const sy1 = Math.min(fb.get_height(), Math.ceil(maxY));
    const cw = sx1 - sx0;
    const ch = sy1 - sy0;
    if (cw <= 1 || ch <= 1)
        return null;
    return { x: sx0, y: sy0, w: cw, h: ch };
}

export const PurrallaxKawaseBlur = GObject.registerClass({
    GTypeName: 'PurrallaxKawaseBlurEffect',
}, class PurrallaxKawaseBlur extends Clutter.Effect {
    _init(params = {}) {
        super._init();
        this._brightness = params.brightness ?? 0.78;
        this._tintR = params.tintR ?? 0.075;
        this._tintG = params.tintG ?? 0.075;
        this._tintB = params.tintB ?? 0.105;
        this._tintA = params.tintA ?? 0.28;
        this._cornerRadius = params.cornerRadius ?? 0;
        this._ctx = null;
        this._cap = null;
        this._down = [];
        this._up = [];
        this._downPipes = [];
        this._upPipes = [];
        this._outPipe = null;
        this._w = 0;
        this._h = 0;
    }

    setCornerRadius(r) {
        const nr = Math.max(0, r);
        if (this._cornerRadius !== nr) {
            this._cornerRadius = nr;
            this.queue_repaint();
        }
    }

    setAppearance({ brightness, tintR, tintG, tintB, tintA } = {}) {
        if (brightness !== undefined) this._brightness = brightness;
        if (tintR !== undefined) this._tintR = tintR;
        if (tintG !== undefined) this._tintG = tintG;
        if (tintB !== undefined) this._tintB = tintB;
        if (tintA !== undefined) this._tintA = tintA;
        this.queue_repaint();
    }

    _release() {
        this._cap = null;
        this._down = [];
        this._up = [];
        this._downPipes = [];
        this._upPipes = [];
        this._outPipe = null;
        this._w = 0;
        this._h = 0;
    }

    _ensureTargets(ctx, w, h) {
        if (this._ctx === ctx && this._w === w && this._h === h && this._outPipe)
            return true;
        this._release();
        this._ctx = ctx;
        const lv = (s, l) => Math.max(2, Math.ceil(s / (1 << l)));
        try {
            this._cap = makeTarget(ctx, w, h);
            this._down = [
                makeTarget(ctx, lv(w, 1), lv(h, 1)),
                makeTarget(ctx, lv(w, 2), lv(h, 2)),
                makeTarget(ctx, lv(w, 3), lv(h, 3)),
            ];
            this._up = [
                makeTarget(ctx, lv(w, 2), lv(h, 2)),
                makeTarget(ctx, lv(w, 1), lv(h, 1)),
            ];
            this._downPipes = [
                makePassPipe(ctx, this._cap.tex, 'dk_down', DOWNSAMPLE_DECL, DOWNSAMPLE_CODE),
                makePassPipe(ctx, this._down[0].tex, 'dk_down', DOWNSAMPLE_DECL, DOWNSAMPLE_CODE),
                makePassPipe(ctx, this._down[1].tex, 'dk_down', DOWNSAMPLE_DECL, DOWNSAMPLE_CODE),
            ];
            setF(this._downPipes[0], 'hp_x', 0.5 / this._cap.w);
            setF(this._downPipes[0], 'hp_y', 0.5 / this._cap.h);
            setF(this._downPipes[1], 'hp_x', 0.5 / this._down[0].w);
            setF(this._downPipes[1], 'hp_y', 0.5 / this._down[0].h);
            setF(this._downPipes[2], 'hp_x', 0.5 / this._down[1].w);
            setF(this._downPipes[2], 'hp_y', 0.5 / this._down[1].h);

            this._upPipes = [
                makePassPipe(ctx, this._down[2].tex, 'dk_up', UPSAMPLE_DECL, UPSAMPLE_CODE),
                makePassPipe(ctx, this._up[0].tex, 'dk_up', UPSAMPLE_DECL, UPSAMPLE_CODE),
            ];
            setF(this._upPipes[0], 'hp_x', 0.5 / this._down[2].w);
            setF(this._upPipes[0], 'hp_y', 0.5 / this._down[2].h);
            setF(this._upPipes[1], 'hp_x', 0.5 / this._up[0].w);
            setF(this._upPipes[1], 'hp_y', 0.5 / this._up[0].h);

            this._outPipe = makePassPipe(ctx, this._up[1].tex, 'dk_out', OUTPUT_DECL, OUTPUT_CODE);
            setF(this._outPipe, 'hp_x', 0.5 / this._up[1].w);
            setF(this._outPipe, 'hp_y', 0.5 / this._up[1].h);
            this._w = w;
            this._h = h;
            return true;
        } catch (_e) {
            this._release();
            return false;
        }
    }

    vfunc_paint_node(node, paintContext) {
        const actor = this.get_actor();
        if (!actor || actor.width <= 1 || actor.height <= 1)
            return;
        const fb = paintContext?.get_framebuffer?.();
        if (!fb)
            return;
        const rect = actorFbRect(actor, fb);
        if (!rect)
            return;
        const ctx = fb.get_context?.() ?? global.stage.get_context().get_backend().get_cogl_context();
        if (!ctx || !this._ensureTargets(ctx, rect.w, rect.h))
            return;

        // Single GPU blit of only this actor's region from the stage framebuffer.
        blitFramebuffer(fb, this._cap.fb, rect.x, rect.y, 0, 0, rect.w, rect.h);

        // 3 downsample passes (1/2 -> 1/4 -> 1/8) + 2 upsample passes.
        addPass(node, this._down[0], this._downPipes[0], rect.w, rect.h, 'purr-dk-d1');
        addPass(node, this._down[1], this._downPipes[1], rect.w, rect.h, 'purr-dk-d2');
        addPass(node, this._down[2], this._downPipes[2], rect.w, rect.h, 'purr-dk-d3');
        addPass(node, this._up[0], this._upPipes[0], rect.w, rect.h, 'purr-dk-u1');
        addPass(node, this._up[1], this._upPipes[1], rect.w, rect.h, 'purr-dk-u2');

        // Fused final output pass: brightness + tint + dither + SDF rounded corners.
        const op = actor.get_paint_opacity() / 255.0;
        sharedColor.init_from_4f(op, op, op, op);
        this._outPipe.set_color(sharedColor);
        setF(this._outPipe, 'brightness', this._brightness);
        setF(this._outPipe, 'tint_r', this._tintR);
        setF(this._outPipe, 'tint_g', this._tintG);
        setF(this._outPipe, 'tint_b', this._tintB);
        setF(this._outPipe, 'tint_a', this._tintA);
        setF(this._outPipe, 'out_w', actor.width);
        setF(this._outPipe, 'out_h', actor.height);
        setF(this._outPipe, 'corner_r', this._cornerRadius);

        const outNode = new Clutter.PipelineNode(this._outPipe);
        outNode.set_name('purr-dk-out');
        drawRect(outNode, 0, 0, actor.width, actor.height);
        node.add_child(outNode);
    }

    vfunc_set_actor(actor) {
        if (!actor)
            this._release();
        super.vfunc_set_actor(actor);
    }
});
