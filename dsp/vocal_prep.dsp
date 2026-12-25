declare name "VocalPrep";
declare author "Hung";
declare version "1.0.0";
declare description "1-touch rough vocal and voiceover prep strip";

import("stdfaust.lib");

// --- Giao dien dieu khien ---
ui(x) = vgroup("Vocal Rough Prep", x);

mode     = ui(checkbox("[0] Voiceover Mode"));
in_trim  = ui(hslider("[1] Input Trim [unit:dB]", 0, -18, 18, 0.5)) : ba.db2linear : si.smoo;
clean    = (ui(hslider("[2] Clean HPF + Gate [unit:%]", 45, 0, 100, 1)) / 100.0) : si.smoo;
anti_mud = (ui(hslider("[3] Anti-Mud 230Hz [unit:%]", 40, 0, 100, 1)) / 100.0) : si.smoo;
de_ess   = (ui(hslider("[4] De-Ess S-X [unit:%]", 35, 0, 100, 1)) / 100.0) : si.smoo;
smooth   = (ui(hslider("[5] Smooth Comp [unit:%]", 50, 0, 100, 1)) / 100.0) : si.smoo;
clarity  = (ui(hslider("[6] Clarity 6.5kHz [unit:%]", 30, 0, 100, 1)) / 100.0) : si.smoo;
out_gain = ui(hslider("[7] Output Gain [unit:dB]", 0, -12, 18, 0.5)) : ba.db2linear : si.smoo;

is_vo = mode : si.smoo;

// --- Tham so noi bo ---
hpf_hz       = 75.0 + clean * (25.0 + is_vo * 10.0);
gate_thresh  = -56.0 + clean * 16.0;
gate_ratio   = 2.2 + is_vo * 0.6;
mud_db       = 0.0 - anti_mud * 5.0;
peak_thresh  = -14.0 - smooth * 8.0;
level_thresh = -18.0 - smooth * 10.0;
level_ratio  = 2.0 + is_vo * 0.5 + smooth * 2.0;
clarity_db   = clarity * 4.0;
auto_makeup  = (smooth * 4.5 + is_vo * 2.5) : ba.db2linear;
ceiling_db   = -3.0 + is_vo * 2.0;

// --- Soft Expander (ha on khoang nghi khong cat cut duoi chu) ---
soft_expander(thresh_db, ratio, max_atten_db, x) = x * gain
with {
    env      = max(0.000001, (x : an.amp_follower_ar(0.004, 0.14)));
    env_db   = env : ba.linear2db;
    below_db = max(0.0, thresh_db - env_db);
    atten_db = min(max_atten_db, below_db * (ratio - 1.0));
    gain     = (0.0 - atten_db) : ba.db2linear;
};

// --- De-Esser tach dai 5.5 - 9.5 kHz ---
de_esser(amount, x) = x - sib * (1.0 - gain)
with {
    sib       = x : fi.bandpass(2, 5500.0, 9500.0);
    env       = max(0.000001, (sib : an.amp_follower_ar(0.002, 0.045)));
    env_db    = env : ba.linear2db;
    thresh_db = -18.0 - amount * 16.0;
    ratio     = 1.0 + amount * 4.0;
    over_db   = max(0.0, env_db - thresh_db);
    reduc_db  = min(8.0, over_db * (1.0 - 1.0 / ratio));
    gain      = (0.0 - reduc_db) : ba.db2linear;
};

// --- Khoa dinh chong vo ---
safety_clip(cdb, x) = min(clin, max(0.0 - clin, x))
with {
    clin = cdb : ba.db2linear;
};

// --- Chuoi xu ly 1 kenh ---
vocal_chain =
    *(in_trim)
    : fi.highpass(2, hpf_hz)
    : soft_expander(gate_thresh, gate_ratio, 18.0)
    : fi.peak_eq(mud_db, 230.0, 210.0)
    : de_esser(de_ess)
    : co.compressor_mono(4.5, peak_thresh, 0.003, 0.045)
    : co.compressor_mono(level_ratio, level_thresh, 0.018, 0.140)
    : fi.high_shelf(clarity_db, 6500.0)
    : *(auto_makeup)
    : *(out_gain)
    : co.compressor_mono(20.0, ceiling_db, 0.0005, 0.080)
    : safety_clip(ceiling_db);

process = vocal_chain, vocal_chain;
