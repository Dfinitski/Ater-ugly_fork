/*  fmd.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2013, 2023, 2026 Warren Pratt, NR0V

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.

The author can be reached by email at  

warren@pratt.one
*/

#include "comm.h"

#include "iir.h"
#include "firmin.h"
#include "wcpAGC.h"
typedef struct _fmd
{
	int run;
	int size;
	double* in;
	double* out;
	double rate;
	double f_low;						// audio low cutoff
	double f_high;						// audio high cutoff
	// pll
	double fmin;						// pll - minimum carrier freq to lock
	double fmax;						// pll - maximum carrier freq to lock
	double omega_min;					// pll - minimum lock check parameter
	double omega_max;					// pll - maximum lock check parameter
	double zeta;						// pll - damping factor; as coded, must be <=1.0
	double omegaN;						// pll - natural frequency
	double phs;							// pll - phase accumulator
	double omega;						// pll - locked pll frequency
	double fil_out;						// pll - filter output
	double g1, g2;						// pll - filter gain parameters
	double pllpole;						// pll - pole frequency
	// for dc removal
	double tau;
	double mtau;
	double onem_mtau;
	double fmdc;
	// pll audio gain
	double deviation;
	double again;
	// for de-emphasis filter
	double* audio;
	FIRCORE pde;
	int nc_de;
	int mp_de;
	FCIMP pfcimp;
	double g0_de;
	double g1_de;
	double scale_de;
	int wintype_de;
	// for audio filter
	FIRCORE paud;
	int nc_aud;
	int mp_aud;
	double afgain;
	// CTCSS removal
	SNOTCH sntch;
	int sntch_run;
	double ctcss_freq;
	// detector limiter
	WCPAGC plim;
	int lim_run;
	double lim_gain;
	double lim_pre_gain;
	// AetherSDR (ANAN fork build 1230): CTCSS tone squelch and tone detector.
	// Runs on the discriminator output before the de-emphasis and the audio
	// filter (a->audio), where the sub-audible tone still is.
	int tsq_run;						// gate the audio on the tone
	double tsq_freq;					// the tone to open on, Hz
	int tsq_scan;						// also look for every standard tone
	int tsq_open;						// gate state: the tone is present
	double tsq_gain;					// applied audio gain, ramps 0 <-> 1
	double tsq_step;					// gain step per sample (10 ms ramp)
	int tsq_dec;						// decimation factor to about 2 kHz
	int tsq_cnt;						// samples into the current decimation
	double tsq_fd;						// decimated rate
	double tsq_b[2][3], tsq_a[2][2];	// 4th-order Butterworth low pass, 300 Hz
	double tsq_z[2][2];					// its state (transposed direct form II)
	int tsq_ntone;						// tones followed: [0] the target, [1] [2] its standard
										// neighbours below and above (0 Hz: none), then the scan list
	double tsq_tone[TSQ_MAXT];
	double tsq_c[TSQ_MAXT], tsq_s[TSQ_MAXT];		// oscillators
	double tsq_wc[TSQ_MAXT], tsq_ws[TSQ_MAXT];	// their rotation per decimated sample
	double tsq_are[TSQ_MAXT], tsq_aim[TSQ_MAXT];	// the current sub-block's sums
	double tsq_ap;									// and its sub-audio power
	double tsq_rre[TSQ_MAXT][TSQ_NSUB], tsq_rim[TSQ_MAXT][TSQ_NSUB];
	double tsq_rp[TSQ_NSUB];
	int tsq_sublen;						// decimated samples per sub-block (50 ms)
	int tsq_subcnt;
	int tsq_ring;						// next sub-block slot
	int tsq_filled;						// sub-blocks in the window so far
	int tsq_lowcnt;						// consecutive sub-blocks below the close level
	volatile double tsq_frac;			// target tone power / sub-audio power
	volatile double tsq_level;			// target tone amplitude (1.0 = full deviation)
	volatile double tsq_det;			// scan: the standard tone heard, 0 = none
	volatile double tsq_detfrac;		// and its fraction
} fmd, * FMD;

// AetherSDR: the 50 CTCSS tones (Hz) the program offers (src/core/CtcssTones.h).
static const double tsq_std[TSQ_NSTD] = {
	67.0, 69.3, 71.9, 74.4, 77.0, 79.7, 82.5, 85.4, 88.5, 91.5,
	94.8, 97.4, 100.0, 103.5, 107.2, 110.9, 114.8, 118.8, 123.0, 127.3,
	131.8, 136.5, 141.3, 146.2, 151.4, 156.7, 159.8, 162.2, 165.5, 167.9,
	171.3, 173.8, 177.3, 179.9, 183.5, 186.2, 189.9, 192.8, 196.6, 199.5,
	203.5, 206.5, 210.7, 218.1, 225.7, 229.1, 233.6, 241.8, 250.3, 254.1 };

// Decision levels. frac is the tone's share of the power below 300 Hz: a clean
// tone gives about 1, the squelch noise of no carrier about 0.01, a tone of the
// nearest neighbour (1.4 .. 2.5 Hz away) under 0.05 over the long (0.7 s)
// window. The short window (0.25 s) opens the gate quickly; there the
// neighbours leak more, so it opens only while the target is also stronger
// than both of its standard neighbours.
#define TSQ_OPEN_FRAC		0.30
#define TSQ_CLOSE_FRAC		0.12
#define TSQ_OPEN_LEVEL		0.015		// 75 Hz of tone deviation at 5 kHz
#define TSQ_CLOSE_LEVEL		0.008
#define TSQ_SCAN_FRAC		0.50

static void tsq_setTones (FMD a)
{
	int k, n = 3;
	a->tsq_tone[0] = a->tsq_freq;
	a->tsq_tone[1] = a->tsq_tone[2] = 0.0;
	for (k = 0; k < TSQ_NSTD; k++)
	{
		if (tsq_std[k] < a->tsq_freq - 0.05)
			a->tsq_tone[1] = tsq_std[k];
		else if (tsq_std[k] > a->tsq_freq + 0.05 && a->tsq_tone[2] == 0.0)
			a->tsq_tone[2] = tsq_std[k];
	}
	if (a->tsq_scan)
		for (k = 0; k < TSQ_NSTD; k++)
			a->tsq_tone[n++] = tsq_std[k];
	a->tsq_ntone = n;
	for (k = 0; k < a->tsq_ntone; k++)
	{
		a->tsq_c[k] = 1.0;
		a->tsq_s[k] = 0.0;
		a->tsq_wc[k] = cos (TWOPI * a->tsq_tone[k] / a->tsq_fd);
		a->tsq_ws[k] = sin (TWOPI * a->tsq_tone[k] / a->tsq_fd);
	}
	memset (a->tsq_are, 0, sizeof (a->tsq_are));
	memset (a->tsq_aim, 0, sizeof (a->tsq_aim));
	memset (a->tsq_rre, 0, sizeof (a->tsq_rre));
	memset (a->tsq_rim, 0, sizeof (a->tsq_rim));
	memset (a->tsq_rp, 0, sizeof (a->tsq_rp));
	a->tsq_ap = 0.0;
	a->tsq_subcnt = 0;
	a->tsq_ring = 0;
	a->tsq_filled = 0;
	a->tsq_lowcnt = 0;
	a->tsq_open = 0;
	a->tsq_frac = 0.0;
	a->tsq_level = 0.0;
	a->tsq_det = 0.0;
	a->tsq_detfrac = 0.0;
}

static void tsq_calc (FMD a)
{
	int j;
	a->tsq_dec = (int)(a->rate / 2000.0);
	if (a->tsq_dec < 1) a->tsq_dec = 1;
	a->tsq_fd = a->rate / a->tsq_dec;
	a->tsq_cnt = 0;
	a->tsq_sublen = (int)(0.05 * a->tsq_fd + 0.5);
	if (a->tsq_sublen < 1) a->tsq_sublen = 1;
	a->tsq_step = 1.0 / (0.010 * a->rate);
	a->tsq_gain = a->tsq_run ? 0.0 : 1.0;
	// Two Butterworth sections at 300 Hz (Q 0.5412, 1.3066), at the full rate
	{
		const double q[2] = { 0.54119610, 1.30656296 };
		const double w0 = TWOPI * 300.0 / a->rate;
		const double cw = cos (w0), sw = sin (w0);
		for (j = 0; j < 2; j++)
		{
			const double al = sw / (2.0 * q[j]);
			const double a0 = 1.0 + al;
			a->tsq_b[j][0] = (1.0 - cw) / 2.0 / a0;
			a->tsq_b[j][1] = (1.0 - cw) / a0;
			a->tsq_b[j][2] = (1.0 - cw) / 2.0 / a0;
			a->tsq_a[j][0] = -2.0 * cw / a0;
			a->tsq_a[j][1] = (1.0 - al) / a0;
			a->tsq_z[j][0] = a->tsq_z[j][1] = 0.0;
		}
	}
	tsq_setTones (a);
}

// Sub-block m is one of the TSQ_NSHORT newest (tsq_ring is the next slot).
static int tsq_recent (FMD a, int m)
{
	int age = a->tsq_ring - 1 - m;
	if (age < 0) age += TSQ_NSUB;
	return age < TSQ_NSHORT;
}

// One decimated sample of the low-passed audio into the detector.
static void tsq_sample (FMD a, double x)
{
	int k, m;
	for (k = 0; k < a->tsq_ntone; k++)
	{
		const double c = a->tsq_c[k], s = a->tsq_s[k];
		a->tsq_are[k] += x * c;
		a->tsq_aim[k] -= x * s;
		a->tsq_c[k] = c * a->tsq_wc[k] - s * a->tsq_ws[k];
		a->tsq_s[k] = s * a->tsq_wc[k] + c * a->tsq_ws[k];
	}
	a->tsq_ap += x * x;
	if (++a->tsq_subcnt < a->tsq_sublen)
		return;
	// A sub-block is done: into the ring, and the window (TSQ_NSUB of them) judged.
	for (k = 0; k < a->tsq_ntone; k++)
	{
		// keep the oscillator on the unit circle
		const double g = 1.0 / sqrt (a->tsq_c[k] * a->tsq_c[k] + a->tsq_s[k] * a->tsq_s[k]);
		a->tsq_c[k] *= g;
		a->tsq_s[k] *= g;
		a->tsq_rre[k][a->tsq_ring] = a->tsq_are[k];
		a->tsq_rim[k][a->tsq_ring] = a->tsq_aim[k];
		a->tsq_are[k] = a->tsq_aim[k] = 0.0;
	}
	a->tsq_rp[a->tsq_ring] = a->tsq_ap;
	a->tsq_ap = 0.0;
	a->tsq_subcnt = 0;
	if (++a->tsq_ring >= TSQ_NSUB) a->tsq_ring = 0;
	if (a->tsq_filled < TSQ_NSUB) a->tsq_filled++;
	{
		const double nl = (double)(TSQ_NSUB * a->tsq_sublen);
		const double ns = (double)(TSQ_NSHORT * a->tsq_sublen);
		double pl = 0.0, ps = 0.0, best = 0.0, bestf = 0.0;
		double amps[3] = { 0.0, 0.0, 0.0 }, fracs = 0.0;
		for (m = 0; m < TSQ_NSUB; m++)
		{
			pl += a->tsq_rp[m];
			if (tsq_recent (a, m))
				ps += a->tsq_rp[m];
		}
		pl = pl / nl + 1.0e-30;
		ps = ps / ns + 1.0e-30;
		for (k = 0; k < a->tsq_ntone; k++)
		{
			double re = 0.0, im = 0.0, sre = 0.0, sim = 0.0, amp, frac;
			if (k == 1 || k == 2)
			{
				if (a->tsq_tone[k] == 0.0)
					continue;
			}
			for (m = 0; m < TSQ_NSUB; m++)
			{
				re += a->tsq_rre[k][m];
				im += a->tsq_rim[k][m];
				if (k < 3 && tsq_recent (a, m))
				{
					sre += a->tsq_rre[k][m];
					sim += a->tsq_rim[k][m];
				}
			}
			amp = 2.0 * sqrt (re * re + im * im) / nl;
			frac = 0.5 * amp * amp / pl;
			if (k < 3)
				amps[k] = 2.0 * sqrt (sre * sre + sim * sim) / ns;
			if (k == 0)
			{
				a->tsq_level = amp;
				a->tsq_frac = frac;
				fracs = 0.5 * amps[0] * amps[0] / ps;
			}
			else if (k >= 3 && frac > bestf)
			{
				bestf = frac;
				best = (amp >= TSQ_OPEN_LEVEL) ? a->tsq_tone[k] : 0.0;
			}
		}
		if (a->tsq_scan)
		{
			a->tsq_det = (bestf >= TSQ_SCAN_FRAC) ? best : 0.0;
			a->tsq_detfrac = bestf;
		}
		{
			// the long window over all of it, the short one once it is full
			const int longOk = a->tsq_frac >= TSQ_OPEN_FRAC && a->tsq_level >= TSQ_OPEN_LEVEL;
			const int shortOk = a->tsq_filled >= TSQ_NSHORT
				&& fracs >= TSQ_OPEN_FRAC && amps[0] >= TSQ_OPEN_LEVEL
				&& amps[0] > amps[1] && amps[0] > amps[2];
			if (longOk || shortOk)
			{
				a->tsq_open = 1;
				a->tsq_lowcnt = 0;
			}
			else if (fracs < TSQ_CLOSE_FRAC || amps[0] < TSQ_CLOSE_LEVEL)
			{
				// two sub-blocks running (100 ms) before it closes
				if (++a->tsq_lowcnt >= 2)
					a->tsq_open = 0;
			}
			else
				a->tsq_lowcnt = 0;
		}
	}
}

// The detector over one block of a->audio, then the gate over a->out.
static void xtsq (FMD a)
{
	int i, j;
	if (!a->tsq_run && !a->tsq_scan)
	{
		a->tsq_gain = 1.0;
		return;
	}
	for (i = 0; i < a->size; i++)
	{
		double x = a->audio[2 * i + 0];
		for (j = 0; j < 2; j++)
		{
			const double y = a->tsq_b[j][0] * x + a->tsq_z[j][0];
			a->tsq_z[j][0] = a->tsq_b[j][1] * x - a->tsq_a[j][0] * y + a->tsq_z[j][1];
			a->tsq_z[j][1] = a->tsq_b[j][2] * x - a->tsq_a[j][1] * y;
			x = y;
		}
		if (++a->tsq_cnt >= a->tsq_dec)
		{
			a->tsq_cnt = 0;
			tsq_sample (a, x);
		}
	}
	if (!a->tsq_run)
	{
		a->tsq_gain = 1.0;
		return;
	}
	{
		const double target = a->tsq_open ? 1.0 : 0.0;
		for (i = 0; i < a->size; i++)
		{
			if (a->tsq_gain < target)
			{
				a->tsq_gain += a->tsq_step;
				if (a->tsq_gain > 1.0) a->tsq_gain = 1.0;
			}
			else if (a->tsq_gain > target)
			{
				a->tsq_gain -= a->tsq_step;
				if (a->tsq_gain < 0.0) a->tsq_gain = 0.0;
			}
			a->out[2 * i + 0] *= a->tsq_gain;
			a->out[2 * i + 1] *= a->tsq_gain;
		}
	}
}

void calc_fmd (FMD a)
{
	// pll
	a->omega_min = TWOPI * a->fmin / a->rate;
	a->omega_max = TWOPI * a->fmax / a->rate;
	a->g1 = 1.0 - exp(-2.0 * a->omegaN * a->zeta / a->rate);
	a->g2 = -a->g1 + 2.0 * (1 - exp(-a->omegaN * a->zeta / a->rate) * cos(a->omegaN / a->rate * sqrt(1.0 - a->zeta * a->zeta)));
	a->phs = 0.0;
	a->fil_out = 0.0;
	a->omega = 0.0;
	a->pllpole = a->omegaN * sqrt(2.0 * a->zeta * a->zeta + 1.0 + sqrt((2.0 * a->zeta * a->zeta + 1.0) * (2.0 * a->zeta * a->zeta + 1.0) + 1)) / TWOPI;
	// dc removal
	a->mtau = exp(-1.0 / (a->rate * a->tau));
	a->onem_mtau = 1.0 - a->mtau;
	a->fmdc = 0.0;
	// pll audio gain
	a->again = a->rate / (a->deviation * TWOPI);
	// CTCSS Removal
	// AetherSDR build 1230: the notch's run as set (was always 1 after a rebuild)
	a->sntch = create_snotch(a->sntch_run, a->size, a->out, a->out, (int)a->rate, a->ctcss_freq, 0.0002);
	// AetherSDR build 1230: the tone squelch's detector
	tsq_calc (a);
	// detector limiter
	a->plim = create_wcpagc (
		1,											// run - always ON
		5,											// mode
		1,											// 0 for max(I,Q), 1 for envelope
		a->out,										// input buff pointer
		a->out,										// output buff pointer
		a->size,									// io_buffsize
		(int)a->rate,								// sample rate
		0.001,										// tau_attack
		0.008,										// tau_decay
		4,											// n_tau
		a->lim_gain,								// max_gain (sets threshold, initial value)
		1.0,										// var_gain / slope
		1.0,										// fixed_gain
		1.0,										// max_input
		0.9,										// out_targ
		0.250,										// tau_fast_backaverage
		0.004,										// tau_fast_decay
		4.0,										// pop_ratio
		0,											// hang_enable
		0.500,										// tau_hang_backmult
		0.500,										// hangtime
		2.000,										// hang_thresh
		0.100);										// tau_hang_decay
}

void decalc_fmd (FMD a)
{
	destroy_wcpagc(a->plim);
	destroy_snotch(a->sntch);
}

FMD create_fmd( int run, int size, double* in, double* out, int rate, double deviation, double f_low, double f_high, 
	double fmin, double fmax, double zeta, double omegaN, double tau, double afgain, int sntch_run, double ctcss_freq, 
	int nc_de, int mp_de, int nc_aud, int mp_aud)
{
	FMD a = (FMD) malloc0 (sizeof (fmd));
	a->run = run;
	a->size = size;
	a->in = in;
	a->out = out;
	a->rate = (double)rate;
	a->deviation = deviation;
	a->f_low = f_low;
	a->f_high = f_high;
	a->fmin = fmin;
	a->fmax = fmax;
	a->zeta = zeta;
	a->omegaN = omegaN;
	a->tau = tau;
	a->afgain = afgain;
	a->sntch_run = sntch_run;
	a->ctcss_freq = ctcss_freq;
	a->nc_de = nc_de;
	a->mp_de = mp_de;
	a->nc_aud = nc_aud;
	a->mp_aud = mp_aud;
	a->lim_run = 0;
	a->lim_pre_gain = 0.4;
	a->lim_gain = 2.5;
	a->tsq_run = 0;			// AetherSDR build 1230
	a->tsq_freq = 100.0;
	a->tsq_scan = 0;
	calc_fmd (a);
	// de-emphasis filter
	a->g0_de = +20.0 * log10 (a->f_high / a->f_low);
	a->g1_de = 0.0;
	a->scale_de = 1.0 / (2.0 * a->size);
	a->wintype_de = 0;
	a->pfcimp = build_fcimp (a->nc_de, a->wintype_de);
	a->audio = (double *) malloc0 (a->size * sizeof (complex));
	exec_fcimp (a->pfcimp, a->f_low, a->f_high, a->g0_de, a->g1_de, 1, a->rate, a->scale_de, 0);
	a->pde = create_fircore (a->size, a->audio, a->out, a->nc_de, a->mp_de, 4, get_pfcpulse(a->pfcimp));
	// audio filter
	double* impulse = fir_bandpass(a->nc_aud, 0.8 * a->f_low, 1.1 * a->f_high, a->rate, 0, 1, a->afgain / (2.0 * a->size));
	a->paud = create_fircore (a->size, a->out, a->out, a->nc_aud, a->mp_aud, 4, impulse);
	_aligned_free (impulse);
	return a;
}

void destroy_fmd (FMD a)
{
	destroy_fircore (a->paud);
	destroy_fircore (a->pde);
	_aligned_free (a->audio);
	teardown_fcimp (a->pfcimp);
	decalc_fmd (a);
	_aligned_free (a);
}

void flush_fmd (FMD a)
{
	memset (a->audio, 0, a->size * sizeof (complex));
	flush_fircore (a->pde);
	flush_fircore (a->paud);
	a->phs = 0.0;
	a->fil_out = 0.0;
	a->omega = 0.0;
	a->fmdc = 0.0;
	flush_snotch (a->sntch);
	flush_wcpagc (a->plim);
	tsq_calc (a);			// AetherSDR build 1230
}

void xfmd (FMD a)
{
	if (a->run)
	{
		int i;
		double det, del_out;
		double vco[2], corr[2];
		for (i = 0; i < a->size; i++)
		{
			// pll
			vco[0]  = cos (a->phs);
			vco[1]  = sin (a->phs);
			corr[0] = + a->in[2 * i + 0] * vco[0] + a->in[2 * i + 1] * vco[1];
			corr[1] = - a->in[2 * i + 0] * vco[1] + a->in[2 * i + 1] * vco[0];
			if ((corr[0] == 0.0) && (corr[1] == 0.0)) corr[0] = 1.0;
			det = atan2 (corr[1], corr[0]);
			del_out = a->fil_out;
			a->omega += a->g2 * det;
			if (a->omega < a->omega_min) a->omega = a->omega_min;
			if (a->omega > a->omega_max) a->omega = a->omega_max;
			a->fil_out = a->g1 * det + a->omega;
			a->phs += del_out;
			while (a->phs >= TWOPI) a->phs -= TWOPI;
			while (a->phs < 0.0) a->phs += TWOPI;
			// dc removal, gain, & demod output
			a->fmdc = a->mtau * a->fmdc + a->onem_mtau * a->fil_out;
			a->audio[2 * i + 0] = a->again * (a->fil_out - a->fmdc);
			a->audio[2 * i + 1] = a->audio[2 * i + 0];
		}
		// de-emphasis
		xfircore (a->pde);
		// audio filter
		xfircore (a->paud);
		// CTCSS Removal
		xsnotch (a->sntch);
		if (a->lim_run)
		{
			for (i = 0; i < 2 * a->size; i++)
				a->out[i] *= a->lim_pre_gain;
			xwcpagc (a->plim);
		}
		// AetherSDR build 1230: the CTCSS tone squelch
		xtsq (a);
	}
	else if (a->in != a->out)
		memcpy (a->out, a->in, a->size * sizeof (complex));
}

void setBuffers_fmd (FMD a, double* in, double* out)
{
	decalc_fmd (a);
	a->in = in;
	a->out = out;
	calc_fmd (a);
	setBuffers_fircore (a->pde,  a->audio, a->out);
	setBuffers_fircore (a->paud, a->out, a->out);
	setBuffers_wcpagc (a->plim, a->out, a->out);
}

void setSamplerate_fmd (FMD a, int rate)
{
	decalc_fmd (a);
	a->rate = rate;
	calc_fmd (a);
	// de-emphasis filter
	exec_fcimp (a->pfcimp, a->f_low, a->f_high, a->g0_de, a->g1_de, 1, a->rate, a->scale_de, 0);
	setImpulse_fircore (a->pde, get_pfcpulse(a->pfcimp), 1);
	// audio filter
	double* impulse = fir_bandpass(a->nc_aud, 0.8 * a->f_low, 1.1 * a->f_high, a->rate, 0, 1, a->afgain / (2.0 * a->size));
	setImpulse_fircore (a->paud, impulse, 1);
	_aligned_free (impulse);
	setSamplerate_wcpagc (a->plim, (int)a->rate);
}

void setSize_fmd (FMD a, int size)
{
	decalc_fmd (a);
	_aligned_free (a->audio);
	a->size = size;
	calc_fmd (a);
	a->audio = (double *) malloc0 (a->size * sizeof (complex));
	// de-emphasis filter
	a->scale_de = 1.0 / (2.0 * a->size);
	destroy_fircore (a->pde);
	exec_fcimp(a->pfcimp, a->f_low, a->f_high, a->g0_de, a->g1_de, 1, a->rate, a->scale_de, 0);
	a->pde = create_fircore (a->size, a->audio, a->out, a->nc_de, a->mp_de, 4, get_pfcpulse(a->pfcimp));
	// audio filter
	destroy_fircore (a->paud);
	double* impulse = fir_bandpass(a->nc_aud, 0.8 * a->f_low, 1.1 * a->f_high, a->rate, 0, 1, a->afgain / (2.0 * a->size));
	a->paud = create_fircore (a->size, a->out, a->out, a->nc_aud, a->mp_aud, 4, impulse);
	_aligned_free (impulse);
	setSize_wcpagc (a->plim, a->size);
}

double* getFMDpAudio (int channel)
{
	FMD a = rxa[channel].fmd.p;
	return a->audio;
}

double* getFMDpPllpole (int channel)
{
	FMD a = rxa[channel].fmd.p;
	return &a->pllpole;
}

void setFMDRun(int channel, int run)
{
	FMD a = rxa[channel].fmd.p;
	a->run = run;
}

/********************************************************************************************************
*																										*
*											RXA Properties												*
*																										*
********************************************************************************************************/

PORT
void SetRXAFMDeviation (int channel, double deviation)
{
	FMD a;
	EnterCriticalSection (&ch[channel].csDSP);
	a = rxa[channel].fmd.p;
	a->deviation = deviation;
	a->again = a->rate / (a->deviation * TWOPI);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXACTCSSFreq (int channel, double freq)
{
	FMD a;
	EnterCriticalSection (&ch[channel].csDSP);
	a = rxa[channel].fmd.p;
	a->ctcss_freq = freq;
	SetSNCTCSSFreq (a->sntch, a->ctcss_freq);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXACTCSSRun (int channel, int run)
{
	FMD a;
	EnterCriticalSection (&ch[channel].csDSP);
	a = rxa[channel].fmd.p;
	a->sntch_run = run;
	SetSNCTCSSRun (a->sntch, a->sntch_run);
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXAFMNCde (int channel, int nc)
{
	FMD a;
	EnterCriticalSection (&ch[channel].csDSP);
	a = rxa[channel].fmd.p;
	if (a->nc_de != nc)
	{
		a->nc_de = nc;
		teardown_fcimp (a->pfcimp);
		a->pfcimp = build_fcimp (a->nc_de, a->wintype_de);
		exec_fcimp (a->pfcimp, a->f_low, a->f_high, a->g0_de, a->g1_de, 1, a->rate, a->scale_de, 0);
		setNc_fircore (a->pde, a->nc_de, get_pfcpulse(a->pfcimp));
	}
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXAFMMPde (int channel, int mp)
{
	FMD a;
	a = rxa[channel].fmd.p;
	if (a->mp_de != mp)
	{
		a->mp_de = mp;
		setMp_fircore (a->pde, a->mp_de);
	}
}

PORT
void SetRXAFMNCaud (int channel, int nc)
{
	FMD a;
	double* impulse;
	EnterCriticalSection (&ch[channel].csDSP);
	a = rxa[channel].fmd.p;
	if (a->nc_aud != nc)
	{
		a->nc_aud = nc;
		impulse = fir_bandpass(a->nc_aud, 0.8 * a->f_low, 1.1 * a->f_high, a->rate, 0, 1, a->afgain / (2.0 * a->size));
		setNc_fircore (a->paud, a->nc_aud, impulse);
		_aligned_free (impulse);
	}
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXAFMMPaud (int channel, int mp)
{
	FMD a;
	a = rxa[channel].fmd.p;
	if (a->mp_aud != mp)
	{
		a->mp_aud = mp;
		setMp_fircore (a->paud, a->mp_aud);
	}
}

PORT
void SetRXAFMLimRun (int channel, int run)
{
	FMD a;
	a = rxa[channel].fmd.p;
	EnterCriticalSection(&ch[channel].csDSP);
	if (a->lim_run != run)
	{
		a->lim_run = run;
	}
	LeaveCriticalSection(&ch[channel].csDSP);
}

PORT
void SetRXAFMLimGain (int channel, double gaindB)
{
	double gain = pow(10.0, gaindB / 20.0);
	FMD a = rxa[channel].fmd.p;
	EnterCriticalSection(&ch[channel].csDSP);
	if (a->lim_gain != gain)
	{
		decalc_fmd(a);
		a->lim_gain = gain;
		calc_fmd(a);
	}
	LeaveCriticalSection(&ch[channel].csDSP);
}

PORT
void SetRXAFMAFFilter(int channel, double low, double high)
{
	FMD a = rxa[channel].fmd.p;
	EnterCriticalSection(&ch[channel].csDSP);
	if (a->f_low != low || a->f_high != high)
	{
		a->f_low = low;
		a->f_high = high;
		// de-emphasis filter
		a->g0_de = +20.0 * log10(a->f_high / a->f_low);
		a->g1_de = 0.0;
		exec_fcimp (a->pfcimp, a->f_low, a->f_high, a->g0_de, a->g1_de, 1, a->rate, a->scale_de, 0);
		setImpulse_fircore (a->pde, get_pfcpulse (a->pfcimp), 1);
		// audio filter
		double* impulse = fir_bandpass (a->nc_aud, 0.8 * a->f_low, 1.1 * a->f_high, a->rate, 0, 1, a->afgain / (2.0 * a->size));
		setImpulse_fircore (a->paud, impulse, 1);
		_aligned_free (impulse);
	}
	LeaveCriticalSection(&ch[channel].csDSP);
}

/********************************************************************************************************
*																										*
*							AetherSDR (ANAN fork build 1230): CTCSS tone squelch						*
*																										*
********************************************************************************************************/

PORT
void SetRXACTCSSSqlRun (int channel, int run)
{
	FMD a;
	EnterCriticalSection (&ch[channel].csDSP);
	a = rxa[channel].fmd.p;
	if (a->tsq_run != run)
	{
		a->tsq_run = run;
		a->tsq_gain = run ? 0.0 : 1.0;
		tsq_setTones (a);
	}
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXACTCSSSqlFreq (int channel, double freq)
{
	FMD a;
	if (freq < 30.0 || freq > 300.0) return;
	EnterCriticalSection (&ch[channel].csDSP);
	a = rxa[channel].fmd.p;
	if (a->tsq_freq != freq)
	{
		a->tsq_freq = freq;
		tsq_setTones (a);
	}
	LeaveCriticalSection (&ch[channel].csDSP);
}

PORT
void SetRXACTCSSScan (int channel, int run)
{
	FMD a;
	EnterCriticalSection (&ch[channel].csDSP);
	a = rxa[channel].fmd.p;
	if (a->tsq_scan != run)
	{
		a->tsq_scan = run;
		tsq_setTones (a);
	}
	LeaveCriticalSection (&ch[channel].csDSP);
}

// open: the gate is open (the target tone is heard); frac, level: the target
// tone's share of the sub-audio power and its amplitude (1.0 = the full
// deviation set by SetRXAFMDeviation); heard: with the scan on, the standard
// tone heard (0 = none). Any pointer may be 0.
PORT
void GetRXACTCSSDetect (int channel, int* open, double* frac, double* level, double* heard)
{
	FMD a = rxa[channel].fmd.p;
	if (open)  *open  = a->tsq_open;
	if (frac)  *frac  = a->tsq_frac;
	if (level) *level = a->tsq_level;
	if (heard) *heard = a->tsq_det;
}

