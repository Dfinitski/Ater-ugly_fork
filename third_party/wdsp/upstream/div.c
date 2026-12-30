/*  div.c

This file is part of a program that implements a Software-Defined Radio.

Copyright (C) 2014, 2026 Warren Pratt, NR0V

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
// AetherSDR ANAN fork build 1184: WDSP 2.2.0's Diversity Mixer (up to 8 streams, smooth multiplier
// changes, the Adaptive Null Estimator link) in this 2.10 tree; anull.c is 2.2.0's too.
#include "anull.h"

#define MAX_NR	(8)
#define DIV_LEGACY	(2048)

/********************************************************************************************************
*  AetherSDR ANAN fork build 1217: the wide mixer (SetEXTDIVWide ()).										*
*																										*
*  One complex multiplier nulls one source at one frequency only:  the two paths' delay (feeders,	*
*  the antennas' places) and their filters turn the needed multiplier with frequency, so the null	*
*  is deep at the estimator's centre and shallow tens of kHz away -- a charger's lines across the	*
*  span, nulled in the middle, stayed on the waterfall at the sides.  The estimator already fits	*
*  the multiplier across its band as a straight line with a phase slope (anull.c, final_solve ()),	*
*  and used only its value at the centre.  With the wide mixer on, every stream goes through a		*
*  DIV_WL-tap FIR filter whose response is that whole model (anull_wide ());  the streams without	*
*  it (the reference, manual multipliers, other modes) are one multiplier DIV_WD samples late, so	*
*  all of them stay aligned.  The filter is a frequency-sampling design:  the model sampled at		*
*  DIV_WL points across the sample rate -- the phase slope at every frequency, the straight-line		*
*  change held at its value at the estimation band's edges beyond them -- and beyond +-0.45 of the	*
*  rate run straight between the two edges through +-rate/2, so the response has no step to ring	*
*  on.  New taps are cross-faded over a block, as the multipliers are ramped.							*
********************************************************************************************************/
#define DIV_WL		(32)					// taps
#define DIV_WD		(16)					// delay, samples
#define DIV_TAPER_HZ	(15000.0)			// anull.c's ANULL_TAPER_HZ:  the model's Hz unit

typedef struct _div
{
	int run;
	int nr;							// number of receivers to mix
	int size;						// size of input/output buffers
	double **in;					// input buffers
	double *out;					// output buffer
	int output;						// which rcvr to output; ==nr for mix
	double *Irotate;
	double *Qrotate;
	double *Icur;
	double *Qcur;
	double *Iauto;
	double *Qauto;
	int primed;
	int anull_id;
	int use_auto;
	CRITICAL_SECTION cs_update;
	double *legacy[MAX_NR + 1];					// legacy buffer
	// build 1217: the wide mixer
	int wide;									// 1:  on (SetEXTDIVWide ())
	int use_wide;								// 1:  the estimator's whole model this block
	double Iw1[MAX_NR], Qw1[MAX_NR], wsl[MAX_NR];	// the model's change and phase slope (anull_wide ())
	double wfc, wxmax;							// its centre and reach, Hz
	int wrate;									// the sample rate
	int wprimed;								// 1:  hcur holds taps
	double *hist[MAX_NR];						// each stream's last DIV_WL - 1 samples, complex
	double *hcur[MAX_NR];						// taps in force, complex, DIV_WL
	double *htgt[MAX_NR];						// taps wanted
	int pcur[MAX_NR], ptgt[MAX_NR];				// 1:  the taps are one multiplier at DIV_WD
	double *ext;								// scratch:  history + block per stream, complex
	int ext_cap;								// samples per stream ext holds
	double *tab;								// exp (j 2 pi m (n - DIV_WD) / DIV_WL), complex, [m][n]
} mdiv, *MDIV;

static int div_nr (int nr)
{
	if (nr < 1) return 1;
	if (nr > MAX_NR) return MAX_NR;
	return nr;
}

static MDIV create_div (int run, int nr, int size, double **in, double *out)
{
	int i;
	MDIV a = (MDIV) malloc0 (sizeof (mdiv));
	a->run = run;
	a->nr = div_nr (nr);
	a->size = size;
	a->out = out;
	a->in = (double **) malloc0 ( MAX_NR * sizeof (double *));
	if (in != 0)
		for (i = 0; i < a->nr; i++) a->in[i] = in[i];
	a->Irotate = (double *) malloc0 (MAX_NR * sizeof (double));
	a->Qrotate = (double *) malloc0 (MAX_NR * sizeof (double));
	a->Icur  = (double *) malloc0 (MAX_NR * sizeof (double));
	a->Qcur  = (double *) malloc0 (MAX_NR * sizeof (double));
	a->Iauto = (double *) malloc0 (MAX_NR * sizeof (double));
	a->Qauto = (double *) malloc0 (MAX_NR * sizeof (double));
	a->primed = 0;
	a->anull_id = -1;
	a->use_auto = 0;
	InitializeCriticalSectionAndSpinCount (&a->cs_update, 2500);
	for (i = 0; i < MAX_NR + 1; i++)
		a->legacy[i] = (double *) malloc0 (DIV_LEGACY * sizeof (complex));
	// build 1217: the wide mixer's buffers
	for (i = 0; i < MAX_NR; i++)
	{
		a->hist[i] = (double *) malloc0 ((DIV_WL - 1) * sizeof (complex));
		a->hcur[i] = (double *) malloc0 (DIV_WL * sizeof (complex));
		a->htgt[i] = (double *) malloc0 (DIV_WL * sizeof (complex));
	}
	a->tab = (double *) malloc0 (DIV_WL * DIV_WL * sizeof (complex));
	{
		int m, n;
		for (m = 0; m < DIV_WL; m++)
			for (n = 0; n < DIV_WL; n++)
			{
				double ph = TWOPI * (double)m * (double)(n - DIV_WD) / (double)DIV_WL;
				a->tab[2 * (m * DIV_WL + n) + 0] = cos (ph);
				a->tab[2 * (m * DIV_WL + n) + 1] = sin (ph);
			}
	}
	a->ext = 0;
	a->ext_cap = 0;
	return a;
}

static void destroy_div (MDIV a)
{
	int i;
	DeleteCriticalSection (&a->cs_update);
	for (i = 0; i < MAX_NR + 1; i++)
		_aligned_free (a->legacy[i]);
	for (i = 0; i < MAX_NR; i++)		// build 1217
	{
		_aligned_free (a->hist[i]);
		_aligned_free (a->hcur[i]);
		_aligned_free (a->htgt[i]);
	}
	_aligned_free (a->tab);
	if (a->ext) _aligned_free (a->ext);
	_aligned_free (a->Qauto);
	_aligned_free (a->Iauto);
	_aligned_free (a->Qcur);
	_aligned_free (a->Icur);
	_aligned_free (a->Qrotate);
	_aligned_free (a->Irotate);
	_aligned_free (a->in);
	_aligned_free (a);
}

static void div_wide_clear (MDIV a)		// build 1217
{
	int i;
	for (i = 0; i < MAX_NR; i++)
		memset (a->hist[i], 0, (DIV_WL - 1) * sizeof (complex));
	a->wprimed = 0;
}

static void flush_div (MDIV a)
{
	EnterCriticalSection (&a->cs_update);
	a->primed = 0;
	div_wide_clear (a);
	LeaveCriticalSection (&a->cs_update);
}

// build 1217: the estimator's model for stream i at x Hz from its centre.  The phase
// slope (the paths' delay) holds at any frequency; the straight-line change is held
// at its value at the estimation band's edges beyond them.
static void div_model (MDIV a, int i, double wr, double wi, double x, double* W)
{
	double xl = x > a->wxmax ? a->wxmax : (x < -a->wxmax ? -a->wxmax : x);
	double xr = xl / DIV_TAPER_HZ;
	double br = wr + a->Iw1[i] * xr, bi = wi + a->Qw1[i] * xr;
	double ph = a->wsl[i] * x, c = cos (ph), s = sin (ph);
	W[0] = br * c - bi * s;
	W[1] = br * s + bi * c;
}

// build 1217: stream i's taps -- one multiplier at DIV_WD, or the whole model.
static void div_taps (MDIV a, int i, double wr, double wi, int wide, double* h, int* plain)
{
	int m, n;
	double W[2 * DIV_WL], Wlo[2], Whi[2];
	double rate, lo, hi, lim;
	memset (h, 0, DIV_WL * sizeof (complex));
	if (!wide)
	{
		h[2 * DIV_WD + 0] = wr;
		h[2 * DIV_WD + 1] = wi;
		*plain = 1;
		return;
	}
	rate = (double)a->wrate;
	lim = 0.45 * rate;
	lo = -lim;		// the model up to the streams' usable edges
	hi = lim;
	if (hi <= lo)
	{
		h[2 * DIV_WD + 0] = wr;
		h[2 * DIV_WD + 1] = wi;
		*plain = 1;
		return;
	}
	div_model (a, i, wr, wi, lo - a->wfc, Wlo);
	div_model (a, i, wr, wi, hi - a->wfc, Whi);
	for (m = 0; m < DIV_WL; m++)
	{
		double f = (m < DIV_WL / 2) ? (double)m * rate / DIV_WL : (double)(m - DIV_WL) * rate / DIV_WL;
		if (f >= lo && f <= hi)
			div_model (a, i, wr, wi, f - a->wfc, W + 2 * m);
		else
		{
			// Outside the band: straight from the top edge, through +-rate/2, to the bottom one.
			double fp = (f > hi) ? f : f + rate;
			double t = (fp - hi) / (lo + rate - hi);
			W[2 * m + 0] = Whi[0] + t * (Wlo[0] - Whi[0]);
			W[2 * m + 1] = Whi[1] + t * (Wlo[1] - Whi[1]);
		}
	}
	for (n = 0; n < DIV_WL; n++)
	{
		double hr = 0.0, hq = 0.0;
		for (m = 0; m < DIV_WL; m++)
		{
			double tr = a->tab[2 * (m * DIV_WL + n) + 0], ti = a->tab[2 * (m * DIV_WL + n) + 1];
			hr += W[2 * m + 0] * tr - W[2 * m + 1] * ti;
			hq += W[2 * m + 0] * ti + W[2 * m + 1] * tr;
		}
		h[2 * n + 0] = hr / (double)DIV_WL;
		h[2 * n + 1] = hq / (double)DIV_WL;
	}
	*plain = 0;
}

// build 1217: the wide mixer (see the top).  All streams DIV_WD samples late.
static void xdiv_wide (MDIV a)
{
	int i, j, k, n = a->size, L1 = DIV_WL - 1, stride = a->size + DIV_WL - 1;
	int mix = (a->output == a->nr);
	int kout = (a->output < a->nr) ? a->output : 0;
	double *Itgt = a->use_auto ? a->Iauto : a->Irotate;
	double *Qtgt = a->use_auto ? a->Qauto : a->Qrotate;
	if (a->ext_cap < n)
	{
		if (a->ext) _aligned_free (a->ext);
		a->ext = (double *) malloc0 ((size_t)MAX_NR * (n + DIV_WL) * sizeof (complex));
		a->ext_cap = n;
	}
	for (i = 0; i < a->nr; i++)
	{
		double wr, wi;
		int wide = 0;
		if (mix)
		{
			wr = Itgt[i];
			wi = Qtgt[i];
			wide = a->use_auto && a->use_wide && (a->Iw1[i] != 0.0 || a->Qw1[i] != 0.0 || a->wsl[i] != 0.0);
		}
		else
		{
			wr = (i == kout) ? 1.0 : 0.0;
			wi = 0.0;
		}
		div_taps (a, i, wr, wi, wide, a->htgt[i], &a->ptgt[i]);
	}
	if (!a->wprimed)
	{
		for (i = 0; i < a->nr; i++)
		{
			memcpy (a->hcur[i], a->htgt[i], DIV_WL * sizeof (complex));
			a->pcur[i] = a->ptgt[i];
		}
		a->wprimed = 1;
	}
	// The inputs first (out may be one of them):  history + block, and the new history.
	for (i = 0; i < a->nr; i++)
	{
		double *x = a->ext + 2 * (size_t)i * stride;
		memcpy (x, a->hist[i], L1 * sizeof (complex));
		memcpy (x + 2 * L1, a->in[i], n * sizeof (complex));
		memcpy (a->hist[i], x + 2 * n, L1 * sizeof (complex));
	}
	memset (a->out, 0, n * sizeof (complex));
	for (i = 0; i < a->nr; i++)
	{
		const double *x = a->ext + 2 * (size_t)i * stride;
		const double *hn = a->htgt[i], *ho = a->hcur[i];
		int same = (a->pcur[i] == a->ptgt[i]) && !memcmp (ho, hn, DIV_WL * sizeof (complex));
		if (a->pcur[i] && a->ptgt[i])
		{
			// One multiplier each side:  ramped, as xdiv () does.
			double Ir = ho[2 * DIV_WD + 0], Qr = ho[2 * DIV_WD + 1];
			double dI = (hn[2 * DIV_WD + 0] - Ir) / (double)n, dQ = (hn[2 * DIV_WD + 1] - Qr) / (double)n;
			if (Ir == 0.0 && Qr == 0.0 && dI == 0.0 && dQ == 0.0) continue;
			for (j = 0; j < n; j++)
			{
				double I = x[2 * (L1 + j - DIV_WD) + 0], Q = x[2 * (L1 + j - DIV_WD) + 1];
				double wr = same ? Ir : Ir + (double)(j + 1) * dI;
				double wi = same ? Qr : Qr + (double)(j + 1) * dQ;
				a->out[2 * j + 0] += wr * I - wi * Q;
				a->out[2 * j + 1] += wr * Q + wi * I;
			}
		}
		else
		{
			for (j = 0; j < n; j++)
			{
				double yr = 0.0, yi = 0.0;
				for (k = 0; k < DIV_WL; k++)
				{
					double I = x[2 * (L1 + j - k) + 0], Q = x[2 * (L1 + j - k) + 1];
					yr += hn[2 * k + 0] * I - hn[2 * k + 1] * Q;
					yi += hn[2 * k + 0] * Q + hn[2 * k + 1] * I;
				}
				if (!same)
				{
					// Cross-faded from the taps in force over the block.
					double zr = 0.0, zi = 0.0, g = (double)(j + 1) / (double)n;
					for (k = 0; k < DIV_WL; k++)
					{
						double I = x[2 * (L1 + j - k) + 0], Q = x[2 * (L1 + j - k) + 1];
						zr += ho[2 * k + 0] * I - ho[2 * k + 1] * Q;
						zi += ho[2 * k + 0] * Q + ho[2 * k + 1] * I;
					}
					yr = zr + g * (yr - zr);
					yi = zi + g * (yi - zi);
				}
				a->out[2 * j + 0] += yr;
				a->out[2 * j + 1] += yi;
			}
		}
	}
	for (i = 0; i < a->nr; i++)
	{
		memcpy (a->hcur[i], a->htgt[i], DIV_WL * sizeof (complex));
		a->pcur[i] = a->ptgt[i];
	}
}

static void xdiv (MDIV a)
{
	EnterCriticalSection (&a->cs_update);
	if (a->run && a->wide)			// build 1217
	{
		xdiv_wide (a);
		a->primed = 0;
	}
	else if (a->run)
	{
		if (a->output != a->nr)
		{
			int k = (a->output < a->nr) ? a->output : 0;
			if (a->out != a->in[k])
				memcpy (a->out, a->in[k], a->size * sizeof (complex));
			a->primed = 0;
		}
		else
		{
			int i, j;
			double I, Q;
			double *Itgt = a->use_auto ? a->Iauto : a->Irotate;
			double *Qtgt = a->use_auto ? a->Qauto : a->Qrotate;
			if (!a->primed)
			{
				memcpy (a->Icur, Itgt, a->nr * sizeof (double));
				memcpy (a->Qcur, Qtgt, a->nr * sizeof (double));
				a->primed = 1;
			}
			memset (a->out, 0, a->size * sizeof (complex));
			for (i = 0; i < a->nr; i++)
			{
				if (Itgt[i] == a->Icur[i] && Qtgt[i] == a->Qcur[i])
				{
					double Ir = a->Icur[i], Qr = a->Qcur[i];
					for (j = 0; j < a->size; j++)
					{
						I = a->in[i][2 * j + 0];
						Q = a->in[i][2 * j + 1];
						a->out[2 * j + 0] += Ir * I - Qr * Q;
						a->out[2 * j + 1] += Ir * Q + Qr * I;
					}
				}
				else
				{
					double dI = (Itgt[i] - a->Icur[i]) / (double)a->size;
					double dQ = (Qtgt[i] - a->Qcur[i]) / (double)a->size;
					for (j = 0; j < a->size; j++)
					{
						double Ir = a->Icur[i] + (double)(j + 1) * dI;
						double Qr = a->Qcur[i] + (double)(j + 1) * dQ;
						I = a->in[i][2 * j + 0];
						Q = a->in[i][2 * j + 1];
						a->out[2 * j + 0] += Ir * I - Qr * Q;
						a->out[2 * j + 1] += Ir * Q + Qr * I;
					}
					a->Icur[i] = Itgt[i];
					a->Qcur[i] = Qtgt[i];
				}
			}
		}
	}
	else
	{
		if (a->out != a->in[0])
			memcpy (a->out, a->in[0], a->size * sizeof (complex));
		a->primed = 0;
		if (a->wide && a->wprimed) div_wide_clear (a);	// build 1217: no stale history next time
	}
	LeaveCriticalSection (&a->cs_update);
}


#define MAX_EXT_DIVS	(2)
static __declspec (align (16)) MDIV pdiv[MAX_EXT_DIVS];

static MDIV div_ext (int id)
{
	if (id < 0 || id >= MAX_EXT_DIVS) return 0;
	return pdiv[id];
}

PORT
void create_divEXT (int id, int run, int nr, int size)
{
	if (id < 0 || id >= MAX_EXT_DIVS) return;
	if (pdiv[id]) destroy_div (pdiv[id]);
	pdiv[id] = create_div (run, nr, size, 0, 0);
}

PORT
void destroy_divEXT (int id)
{
	MDIV a = div_ext (id);
	if (!a) return;
	destroy_div (a);
	pdiv[id] = 0;
}

PORT
void flush_divEXT (int id)
{
	MDIV a = div_ext (id);
	if (a) flush_div (a);
}

PORT
void xdivEXT (int id, int nsamples, double **in, double *out)
{
	int i;
	MDIV a = div_ext (id);
	if (!a || nsamples < 1) return;
	EnterCriticalSection (&a->cs_update);
	a->size = nsamples;
	a->out = out;
	for (i = 0; i < a->nr; i++) a->in[i] = in[i];
	if (a->anull_id >= 0 && anull_active (a->anull_id, a->nr))
	{
		anull_feed (a->anull_id, a->nr, nsamples, in);
		a->use_auto = anull_weights (a->anull_id, a->nr, a->Iauto, a->Qauto);
		// build 1217: the rest of the estimator's model, for the wide mixer
		a->use_wide = a->wide && a->use_auto
			&& anull_wide (a->anull_id, a->nr, a->Iw1, a->Qw1, a->wsl, &a->wfc, &a->wxmax, &a->wrate);
	}
	else
	{
		a->use_auto = 0;
		a->use_wide = 0;
	}
	xdiv (a);
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetEXTDIVRun (int id, int run)
{
	MDIV a = div_ext (id);
	if (!a) return;
	EnterCriticalSection (&a->cs_update);
	a->run = run;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetEXTDIVBuffsize (int id, int size)
{
	MDIV a = div_ext (id);
	if (!a) return;
	EnterCriticalSection (&a->cs_update);
	a->size = size;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetEXTDIVNr (int id, int nr)
{
	MDIV a = div_ext (id);
	if (!a || nr < 1 || nr > MAX_NR) return;
	EnterCriticalSection (&a->cs_update);
	a->nr = nr;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetEXTDIVOutput (int id, int output)
{
	MDIV a = div_ext (id);
	if (!a || output < 0 || output > MAX_NR) return;
	EnterCriticalSection (&a->cs_update);
	a->output = output;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetEXTDIVRotate (int id, int nr, double *Irotate, double *Qrotate)
{
	MDIV a = div_ext (id);
	if (!a || nr < 1) return;
	if (nr > MAX_NR) nr = MAX_NR;
	EnterCriticalSection (&a->cs_update);
	memcpy (a->Irotate, Irotate, nr * sizeof (double));
	memcpy (a->Qrotate, Qrotate, nr * sizeof (double));
	LeaveCriticalSection (&a->cs_update);
}

// AetherSDR build 1217: 1:  the wide mixer (see the top); every stream DIV_WD samples late.
PORT
void SetEXTDIVWide (int id, int wide)
{
	MDIV a = div_ext (id);
	if (!a) return;
	wide = wide ? 1 : 0;
	EnterCriticalSection (&a->cs_update);
	if (wide != a->wide)
	{
		a->wide = wide;
		div_wide_clear (a);
		a->primed = 0;
	}
	LeaveCriticalSection (&a->cs_update);
}

PORT
void SetEXTDIVAutoNull (int id, int anull_id)
{
	MDIV a = div_ext (id);
	if (!a) return;
	EnterCriticalSection (&a->cs_update);
	a->anull_id = (anull_id >= 0 && anull_id < MAX_EXT_ANULLS) ? anull_id : -1;
	LeaveCriticalSection (&a->cs_update);
}

PORT
void xdivEXTF (int id, int size, float **input, float *Iout, float *Qout)
{
	int i, j, done, n;
	double *lout;
	MDIV a = div_ext (id);
	if (!a || size < 1) return;
	EnterCriticalSection (&a->cs_update);
	lout = a->legacy[MAX_NR];
	for (done = 0; done < size; done += n)
	{
		n = size - done;
		if (n > DIV_LEGACY) n = DIV_LEGACY;
		a->size = n;
		for (i = 0; i < (a->run ? a->nr : 1); i++)
		{
			for (j = 0; j < n; j++)
			{
				a->legacy[i][2 * j + 0] = (double)input[2 * i + 0][done + j];
				a->legacy[i][2 * j + 1] = (double)input[2 * i + 1][done + j];
			}
			a->in[i] = a->legacy[i];
		}
		a->out = lout;
		xdiv (a);
		for (j = 0; j < n; j++)
		{
			Iout[done + j] = (float)lout[2 * j + 0];
			Qout[done + j] = (float)lout[2 * j + 1];
		}
	}
	LeaveCriticalSection (&a->cs_update);
}