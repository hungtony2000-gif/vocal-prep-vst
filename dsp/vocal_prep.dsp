declare name "VocalPrep";
declare author "Hung";
declare version "3.0.0";
declare description "1-knob auto-adaptive vocal and voiceover prep strip for any voice and mic";

import("stdfaust.lib");

// --- Giao dien 1 nut xoay + 1 o chon che do ---
ui(x) = vgroup("VocalPrep Auto-Adaptive", x);

mode   = ui(checkbox("[0] Che do Giong Doc (bo tick = Vocal Hat)"));
amount = (ui(hslider("[1] Do xu ly [style:knob][unit:%]", 55, 0, 100, 1)) / 100.0) : si.smoo;

is_vo  = mode : si.smoo;

// --- Bo lam muot tu dong bang gia tri khi im lang ---
gated_smooth(active, tau, target) = (target * alpha) : (+ ~ (*(1.0 - alpha)))
with {
    p     = exp(-1.0 / (tau * ma.SR));
    alpha = select2(active, 0.0, 1.0 - p);
};

// --- Do nang luong theo dai tan so (dB) ---
band_db(fl, fu, att, rel, x) =
    x : fi.bandpass(1, fl, fu) : an.amp_follower_ar(att, rel) : max(0.00001) : ba.linear2db;

// --- 1. Tu can am dau vao cho moi loai micro (-12 dB den +20 dB) ---
auto_gain_db(l, r) = gated_smooth(active, 0.55, desired)
with {
    peak    = max(abs(l), abs(r));
    env_db  = peak : an.amp_follower_ar(0.04, 0.30) : max(0.00001) : ba.linear2db;
    active  = env_db > -45.0;
    desired = max(-12.0, min(20.0, -18.0 - env_db));
};

// --- Tham so nen & loc co ban ---
hpf_hz       = 75.0 + amount * (20.0 + is_vo * 15.0);
gate_thresh  = -52.0 + amount * 10.0;
gate_ratio   = 1.0 + amount * (1.4 + is_vo * 0.8);
peak_ratio   = 1.0 + amount * 3.5;
peak_thresh  = -13.0 - amount * 7.0;
level_ratio  = 1.0 + amount * (1.8 + is_vo * 0.8);
level_thresh = -18.0 - amount * 8.0;
auto_makeup  = (amount * (3.0 + is_vo * 2.5)) : ba.db2linear;
ceiling_db   = -3.0 + is_vo * 2.0;

// --- 2. Soft Expander ha on khoang nghi ---
soft_expander(thresh_db, ratio, max_atten_db, x) = x * gain
with {
    env_db   = x : an.amp_follower_ar(0.004, 0.15) : max(0.000001) : ba.linear2db;
    below_db = max(0.0, thresh_db - env_db);
    atten_db = min(max_atten_db, below_db * (ratio - 1.0));
    gain     = (0.0 - atten_db) : ba.db2linear;
};

// --- 3. Relative De-Esser (tu bat am S/X theo ty le, khong phu thuoc giong/mic) ---
de_esser_adaptive(amt, x) = x - sib * (1.0 - gain)
with {
    sib      = x : fi.bandpass(1, 4500.0, 10500.0);
    sib_db   = sib : an.amp_follower_ar(0.002, 0.040) : max(0.00001) : ba.linear2db;
    body_db  = x : fi.bandpass(1, 250.0, 3800.0) : an.amp_follower_ar(0.004, 0.060) : max(0.00001) : ba.linear2db;
    thresh   = -6.0 - amt * 6.0;
    over_db  = max(0.0, (sib_db - body_db) - thresh) * (sib_db > -45.0);
    reduc_db = min(8.0, over_db * amt * 0.85);
    gain     = (0.0 - reduc_db) : ba.db2linear;
};

// --- Khoa dinh an toan ---
safety_clip(cdb, x) = min(clin, max(0.0 - clin, x))
with {
    clin = cdb : ba.db2linear;
};

// --- Chuoi xu ly chinh ---
tail_chain(lm_cut, um_cut, air_db) =
    soft_expander(gate_thresh, gate_ratio, 16.0)
    : fi.peak_eq(lm_cut, 185.0, 110.0)
    : fi.peak_eq(um_cut, 330.0, 170.0)
    : de_esser_adaptive(amount)
    : co.compressor_mono(peak_ratio, peak_thresh, 0.003, 0.045)
    : co.compressor_mono(level_ratio, level_thresh, 0.018, 0.140)
    : fi.high_shelf(air_db, 6000.0)
    : *(auto_makeup)
    : co.compressor_mono(20.0, ceiling_db, 0.0005, 0.080)
    : safety_clip(ceiling_db);

// --- Phan tich thich nghi lien ket stereo + 3 den theo doi ---
process(l, r) = (l_out, r_out)
with {
    // Buoc A: Auto-Leveler truoc khi phan tich
    raw_g = auto_gain_db(l, r);
    eff_g = raw_g * min(1.0, amount * 2.5);
    g_lin = (eff_g : ba.db2linear) : si.smoo;

    l_hp  = (l * g_lin) : fi.highpass(2, hpf_hz);
    r_hp  = (r * g_lin) : fi.highpass(2, hpf_hz);
    m     = (l_hp + r_hp) * 0.5;

    // Buoc B: Tu do vung om 2 dai (185 Hz & 330 Hz) so voi trung am
    mid_db = band_db(500.0, 3200.0, 0.025, 0.14, m);
    lm_db  = band_db(130.0, 240.0, 0.025, 0.14, m);
    um_db  = band_db(250.0, 440.0, 0.025, 0.14, m);

    lm_cut = (0.0 - min(6.0, max(0.0, (lm_db - mid_db) + 4.0) * amount * 0.85)) : si.smoo;
    um_cut = (0.0 - min(5.0, max(0.0, (um_db - mid_db) + 5.0) * amount * 0.75)) : si.smoo;

    // Buoc C: Tu can do sang theo micro (chi do nguyen am, bo qua im lang & tieng S)
    hi_db   = band_db(4500.0, 11000.0, 0.04, 0.25, m);
    voiced  = (mid_db > -38.0) & ((hi_db - mid_db) < -5.0);
    raw_air = max(-1.5, min(4.0, (-14.0 - (hi_db - mid_db)) * 0.55));
    air_db  = gated_smooth(voiced, 0.80, raw_air) * amount;

    // 3 thanh den theo doi plugin dang tu dieu chinh gi
    m_lvl = eff_g : ui(hbargraph("[2] Auto-Level [unit:dB]", -12, 20));
    m_mud = (0.0 - min(lm_cut, um_cut)) : ui(hbargraph("[3] Auto-AntiMud [unit:dB]", 0, 6));
    m_air = air_db : ui(hbargraph("[4] Auto-Tone [unit:dB]", -2, 4));

    l_proc = l_hp : tail_chain(lm_cut, um_cut, air_db);
    r_proc = r_hp : tail_chain(lm_cut, um_cut, air_db);

    l_out = attach(attach(attach(l_proc, m_lvl), m_mud), m_air);
    r_out = r_proc;
};
