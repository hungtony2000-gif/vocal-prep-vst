declare name "VocalPrep";
declare author "Hung";
declare version "0.1.0";
import("stdfaust.lib");

gain = hslider("Gain [unit:dB]", 0, -24, 12, 0.1) : ba.db2linear : si.smoo;
process = *(gain), *(gain);
