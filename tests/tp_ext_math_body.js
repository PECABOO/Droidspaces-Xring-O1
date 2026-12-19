/* Appended after the TP-PURE-MATH block extracted from extension.js. */
let pass = 0;
let fail = 0;
function check(name, cond) {
    if (cond) {
        pass++;
        console.log(`  ok   ${name}`);
    } else {
        fail++;
        console.log(`  FAIL ${name}`);
    }
}
function near(a, b, eps = 1e-9) {
    return Math.abs(a - b) <= eps;
}

const SPEED = 0.4;
const MULT = 1.15;
const THRESH = 0.0012;
const CANCEL = 0.12;
const U_X = 400 * 2.5 / 3683; // bridge GNOME units per raw X
const U_Y = 300 * 2.5 / 2175; // bridge GNOME units per raw Y

console.log('== extension pure math: geometry / 1:1 scaling ==');
check('full raw X 3683 -> 1000 bridge units -> 1.0 progress',
    near(tpProgressDelta(3683 * U_X, 400, SPEED), 1.0, 1e-12));
check('full raw Y 2175 -> 750 bridge units -> 1.0 progress',
    near(tpProgressDelta(2175 * U_Y, 300, SPEED), 1.0, 1e-12));
check('20% raw X -> 0.2 progress (1:1)',
    near(tpProgressDelta(0.2 * 3683 * U_X, 400, SPEED), 0.2, 1e-12));
check('decay tau = -1/ln(0.997) ~= 332.83ms',
    near(TP_TAU_MS, 332.833, 0.01));

console.log('== extension pure math: slow 1:1 drag ==');
{
    const hist = new TouchpadProgressHistory(() => SPEED, () => 400);
    hist.setBaseDistance(400);
    let progress = 0;
    hist.append(0, 0); // begin
    let linear = true;
    let prev = 0;
    const frames = 15;
    const totalUnits = 200; // 20% of 1000-unit full travel
    for (let i = 1; i <= frames; i++) {
        const t = i * 40; // 600ms slow drag
        const d = totalUnits / frames;
        hist.append(t, d);
        const pd = tpProgressDelta(d, 400, SPEED);
        progress += pd;
        if (progress <= prev || !near(progress, i / frames * 0.2, 1e-12))
            linear = false;
        prev = progress;
    }
    check('progress updates linearly 1:1 every frame', linear &&
        near(progress, 0.2, 1e-12));
    hist.trim(600);
    const v = hist.calculateVelocity();
    check('slow drag velocity below flick threshold', v > 0 && v < THRESH);
    const end = tpProjectEndProgress(progress, v, [0, 1], THRESH,
        CANCEL, 0, MULT, 0);
    check('slow drag 20% cancels back to 0 (no misfire)', end === 0);
}

console.log('== extension pure math: fast 120ms flick ==');
{
    const hist = new TouchpadProgressHistory(() => SPEED, () => 400);
    hist.setBaseDistance(400);
    let progress = 0;
    hist.append(0, 0); // begin
    const frames = 15;
    const totalUnits = 200; // 20% travel in 112ms
    let lastT = 0;
    for (let i = 0; i < frames; i++) {
        const t = i * 8;
        const d = totalUnits / frames;
        hist.append(t, d);
        progress += tpProgressDelta(d, 400, SPEED);
        lastT = t;
    }
    hist.trim(lastT);
    const v = hist.calculateVelocity();
    check('120ms flick velocity exceeds flick threshold',
        v > THRESH && near(v, 0.2 / 112, 1e-6));
    const proj = tpProjectEndProgress(progress, v, [0, 1], THRESH,
        CANCEL, 0, MULT, 0);
    check('flick projection advances past halfway (endProgress=1)',
        proj > 0.5 && near(proj,
            0.2 + v * MULT * TP_TAU_MS, 1e-9));
    const vNoMult = tpProjectEndProgress(progress, v, [0, 1], THRESH,
        CANCEL, 0, 1.0, 0);
    check('velocity multiplier increases throw', proj > vNoMult);
}

console.log('== extension pure math: direction reversal ==');
{
    const hist = new TouchpadProgressHistory(() => SPEED, () => 400);
    hist.setBaseDistance(400);
    let progress = 0;
    hist.append(0, 0);
    // +0.30 over 0..160ms (21 frames, 8ms)
    for (let i = 0; i <= 20; i++) {
        const t = i * 8;
        const d = 0.30 / 21 * 400 / SPEED; // bridge units
        hist.append(t, d);
        progress += tpProgressDelta(d, 400, SPEED);
    }
    check('forward phase reaches 0.30', near(progress, 0.30, 1e-9));
    // reverse -0.25 over 168..248ms (11 frames)
    const beforeReverse = progress;
    for (let i = 0; i < 11; i++) {
        const t = 168 + i * 8;
        const d = -0.25 / 11 * 400 / SPEED;
        hist.append(t, d);
        progress += tpProgressDelta(d, 400, SPEED);
    }
    check('reverse drag moves progress back to 0.05',
        progress < beforeReverse && near(progress, 0.05, 1e-9));
    hist.trim(248);
    const v = hist.calculateVelocity();
    check('velocity follows reversed direction', v < 0);
    const end = tpProjectEndProgress(progress, v, [0, 1], THRESH,
        CANCEL, 0, MULT, 0);
    check('reversed flick does not advance forward', end === 0);
}

console.log('== extension pure math: lift-off without velocity kill ==');
{
    const mkHist = () => {
        const h = new TouchpadProgressHistory(() => SPEED, () => 400);
        h.setBaseDistance(400);
        h.append(0, 0);
        for (let i = 0; i < 15; i++) {
            const t = i * 8;
            const d = 200 / 15;
            h.append(t, d);
        }
        return h;
    };
    const clean = mkHist();
    clean.trim(112);
    const vClean = clean.calculateVelocity();

    const tail = mkHist();
    // trailing zero-delta release ticks after last motion at t=112
    tail.append(120, 0);
    tail.append(128, 0);
    tail.append(136, 0);
    // delayed END timestamp 100ms after last real motion (libinput debounce)
    tail.trim(212);
    const vTail = tail.calculateVelocity();
    check('zero-delta tail does not dilute velocity', near(vTail, vClean, 1e-12));
    const proj = tpProjectEndProgress(0.2, vTail, [0, 1], THRESH,
        CANCEL, 0, MULT, 0);
    check('lift-off keeps flick advancing (no GNOME snap-back)', proj > 0.5);

    const late = mkHist();
    late.append(120, 0);
    late.trim(112 + 16); // 16ms trailing_release_ticks window
    check('16ms trailing release preserves velocity',
        near(late.calculateVelocity(), vClean, 1e-12));

    const held = mkHist();
    held.append(120, 0);
    // genuine 400ms stationary hold then lift: motion must decay
    held.trim(112 + 400);
    check('true long hold decays velocity to 0',
        held.calculateVelocity() === 0);
}

console.log('== extension pure math: cancel threshold / bounds ==');
{
    const vLow = 0.0002;
    check('low velocity near cancel point snaps to cancelProgress',
        tpProjectEndProgress(0.10, vLow, [0, 1], THRESH, CANCEL, 0, MULT, 0) === 0);
    check('low velocity away from cancel snaps to nearest',
        tpProjectEndProgress(0.60, vLow, [0, 1], THRESH, CANCEL, 0, MULT, 1) === 1);
    const pClamp = tpProjectEndProgress(0.9, 0.01, [0, 1], THRESH,
        CANCEL, 0, MULT, 1);
    check('projection clamps to workspace bounds', pClamp === 1);
}

console.log(`== ext math: pass=${pass} fail=${fail} ==`);
if (fail)
    process.exit(1);
