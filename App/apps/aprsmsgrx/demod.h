/* Bell 202 demodulator adapted from APRS RX, copyright 2026 Armel F4HWN.
 * SPDX-License-Identifier: Apache-2.0
 */
#define BP_B0 5356
#define BP_A1 (-10714)
#define BP_A2 5673
#define AGC_ATT 5
#define AGC_DEC 10
#define PK_MIN 16
#define PLL_STEP 8192
#define PLL_CTR 36864
#define PLL_SHIFT 2
#define RX_FRAME_MAX 330u

typedef struct {
    int32_t dc, x1, x2, y1, y2, im, qm, is, qs, pm, ps;
    uint32_t r, ks;
    int16_t ring[8][4];
    int8_t cm[8], cs[48];
} dem_t;

_Static_assert(offsetof(dem_t, cm) == 116u && sizeof(dem_t) == 172u,
               "initial decoder state asset must match dem_t");

typedef struct {
    int32_t dprev, phase;
    uint16_t n, crc;
    uint8_t wa, wb, last, sr, ones, byte, nb, inframe;
    uint16_t ready_len;
    uint8_t buf[RX_FRAME_MAX];
} sl_t;

__attribute__((noinline))
static void hdlcBit(sl_t *m, uint8_t bit)
{
    m->sr = (uint8_t)((m->sr >> 1) | (bit << 7));
    if (m->sr == 0x7eu) {
        if (m->inframe && m->n >= 18u && m->crc == 0xf0b8u)
            m->ready_len = m->n;
        m->inframe = 1;
        m->n = 0;
        m->crc = 0xffffu;
        m->ones = m->byte = m->nb = 0;
        return;
    }
    if (bit) {
        if (++m->ones > 6u) { m->ones = 7; m->inframe = 0; return; }
    } else {
        if (m->ones == 5u) { m->ones = 0; return; }
        m->ones = 0;
    }
    if (!m->inframe) return;
    m->byte |= (uint8_t)(bit << m->nb);
    if (++m->nb == 8u) {
        /* The first AX.25 address byte must be shifted ASCII. Flag detection
         * keeps housekeeping out of the preamble and this check rejects noise. */
        if (!m->n && ((m->byte & 1u) || !callsign_char((char)(m->byte >> 1))))
            m->inframe = 0;
        else if (m->n < RX_FRAME_MAX) {
            m->crc = ax25_crc_byte(m->crc, m->byte);
            m->buf[m->n++] = m->byte;
        } else m->inframe = 0;
        m->byte = m->nb = 0;
    }
}

/* |(i, q)| ~ max + 3/8 min */
static int32_t mag(int32_t i,int32_t q){
    if(i<0) i=-i;
    if(q<0) q=-q;
    if(i<q){ int32_t t=i; i=q; q=t; }
    return i+(q>>2)+(q>>3);
}

/* Magnitude of one tone and its peak tracker (AGC). Not inlined: one copy for
 * both tones, two calls per sample. */
__attribute__((noinline))
static int32_t tone(int32_t i,int32_t q,int32_t *pk){
    int32_t mt=mag(i,q), p=*pk;
    p+= mt>p ? (mt-p)>>AGC_ATT : -(p>>AGC_DEC);
    if(p<PK_MIN) p=PK_MIN;
    *pk=p;
    return mt;
}

/* ---- front end, one ADC sample: *a = Mm*Ps, *b = Ms*Pm (each tone over its
 * own peak, without division; both stay below ~2^21) ---- */
static void front(dem_t *m,int32_t adc,int32_t *a,int32_t *b){
    m->dc+=((adc<<4)-m->dc)>>6;
    int32_t x=adc-(m->dc>>4);
    int32_t y=(BP_B0*(x-m->x2)-BP_A1*m->y1-BP_A2*m->y2)>>14;
    m->x2=m->x1; m->x1=x; m->y2=m->y1; m->y1=y;

    /* sliding correlators over one bit; the sine is the cos table 3/4 period ahead.
     * At 9.6 kHz one bit and one 1200 Hz period are both 8 samples: the ring slot
     * is also the 1200 Hz table phase. */
    int16_t *o=m->ring[m->r];
    uint32_t k=m->ks+12u; if(k>=48u) k-=48u;
    int32_t p;
    p=(y*m->cm[m->r])>>8;               m->im+=p-o[0]; o[0]=(int16_t)p;
    p=(y*m->cm[(m->r+6u)&7u])>>8;       m->qm+=p-o[1]; o[1]=(int16_t)p;
    p=(y*m->cs[m->ks])>>8;              m->is+=p-o[2]; o[2]=(int16_t)p;
    p=(y*m->cs[k])>>8;                  m->qs+=p-o[3]; o[3]=(int16_t)p;
    m->r=(m->r+1u)&7u;
    if(++m->ks>=48u) m->ks=0;

    int32_t mm=tone(m->im,m->qm,&m->pm), ms=tone(m->is,m->qs,&m->ps);
    *a=mm*m->ps;
    *b=ms*m->pm;
}

/* ---- slicer: decision sign(wa*a - wb*b), DPLL, NRZI, HDLC ---- */
static void slice(sl_t *m,int32_t a,int32_t b){
    int32_t d=a*m->wa-b*m->wb;
    /* DPLL: a bit at each phase wrap (mid-bit), transitions pulled to mid-phase */
    m->phase+=PLL_STEP;
    if((d>0)!=(m->dprev>0)) m->phase+=(PLL_CTR-m->phase)>>PLL_SHIFT;
    m->dprev=d;
    if(m->phase>=65536){
        m->phase-=65536;
        uint8_t lv=d>0;
        hdlcBit(m,lv==m->last);           /* NRZI: no change = 1 */
        m->last=lv;
    }
}
