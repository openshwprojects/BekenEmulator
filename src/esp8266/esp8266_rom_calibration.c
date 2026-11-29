/* Self-authored LX106 call0 compatibility routines. These execute only when
 * no silicon ROM is supplied. Contract checked against rom_pbus_dco___SA2
 * (40007bf0) in the ROM identified by esp8266_rom_phy.h. Keep measurements,
 * table indirection, retry limits and arithmetic visible to guest execution. */
typedef unsigned int u32;
typedef int s32;
typedef short s16;
typedef unsigned char u8;
typedef signed char s8;
typedef u32 (*Read)(u32,u32);
typedef void (*Force)(u32,u32,u32);
typedef void (*Measure)(u32,u32,s32 *);
typedef s32 (*Absolute)(s32);
typedef void (*Delay)(u32);
typedef int (*Print)(const char *,...);
typedef u32 (*NoArgs)(void);
typedef s32 (*Divide)(s32,s32);
#define PHY(type,slot) ((type)((*(volatile u32 * volatile *)0x3fffc730)[slot]))

u32 pbus_dco_sa2(u32 duration,s16 *output,u32 wait,u32 summary,u32 verbose)
{
    u32 coarse=PHY(Read,44)(3,1),bits=coarse&0x7c;
    unsigned count=0,stage,shift;
    while(bits) { count+=bits&1;bits>>=1; }
    const unsigned fine=(PHY(Read,44)(3,2)>>3)&255;
    PHY(Force,43)(4,2,256);
    PHY(Force,43)(5,2,256);
    const unsigned first_shift=count+6;
    s32 threshold=count<3?2:count<4?5:10;
    const s32 later_threshold=count<4?2:5;
    shift=first_shift;
    for(stage=0;stage<2;++stage) {
        s32 i=512,q=512,measurement[2];unsigned attempt;
        s16 *pair=output+stage*2;
        for(attempt=0;attempt<12;++attempt) {
            pair[0]=(s16)((i+1)>>1);
            PHY(Force,43)(4,stage+1,(u32)((i+1)>>1)&65535);
            pair[1]=(s16)((q+1)>>1);
            PHY(Force,43)(5,stage+1,(u32)((q+1)>>1)&65535);
            ((Delay)0x40002ecc)(wait);
            PHY(Measure,4)(1,duration,measurement);
            if(verbose) {
                ((Print)0x40001d14)((const char *)0x3fffd920,i,q);
                ((Print)0x40001d14)((const char *)0x3fffd92c,measurement[0],measurement[1]);
            }
            if(PHY(Absolute,0)(measurement[0])<=threshold &&
               PHY(Absolute,0)(measurement[1])<=threshold)break;
            const u32 scale=stage?40:((volatile u8 *)0x3fffc850)[fine];
            const s32 di=(s32)((u32)measurement[0]*scale)>>(shift&31);
            const s32 dq=(s32)((u32)measurement[1]*scale)>>(shift&31);
            i=(s16)((u32)i-(u32)di);q=(s16)((u32)q-(u32)dq);
            i=i<0?0:i>1023?1023:i;
            q=q<0?0:q>1023?1023:q;
        }
        coarse=((coarse>>2)&3)+((coarse>>4)&1);
        threshold=later_threshold;
        shift=coarse?(coarse<2?5:6):4;
        if(summary)((Print)0x40001d14)((const char *)0x3fffd934,stage+1,count,fine,
                                     measurement[0],measurement[1],pair[0],pair[1]);
        if(verbose)((Print)0x40001d14)((const char *)0x3fffd96c);
    }
    if(summary)((Print)0x40001d14)((const char *)0x3fffd96c);
    return 128;
}

/* iq_est_enable/disable (40006430/40006400) operate the real acquisition
 * registers; the hardware model owns completion and measured sums. */
u32 iq_est_disable(void)
{
    volatile u32 *control=(volatile u32 *)0x6000057c;
    *control=(*control&0xfffa0001u)|0x1000;
    const u32 result=*control&~1u;
    *control=result;
    return result;
}
u32 iq_est_enable(u32 mode,u32 count_minus_one)
{
    volatile u32 *control=(volatile u32 *)0x6000057c;
    *control=*control|1;
    *control=(*control&0xfffa0001u)|(mode<<18)|((count_minus_one&32767)<<2)|2;
    while((s32)*control>=0) {}
    return mode;
}
u32 dc_iq_est(u32 mode,u32 count_minus_one,s32 *output)
{
    PHY(Read,13)(mode,count_minus_one);
    const s32 divisor=(s32)(count_minus_one+1);
    output[0]=((Divide)0x4000dc88)((s32)*(volatile u32 *)0x600005dc>>6,divisor);
    output[1]=((Divide)0x4000dc88)((s32)*(volatile u32 *)0x600005e0>>6,divisor);
    return PHY(NoArgs,12)();
}

/* rom_set_loopback_gain (400067c8): each PBUS update resolves the current
 * callback table, including changes made by an earlier update. */
u32 set_loopback_gain(u32 attenuation,u32 transmit,u32 coarse,u32 fine)
{
    typedef u32 (*Write)(u32,u32,u32);
    PHY(Write,43)(2,1,0x185);
    PHY(Write,43)(7,1,attenuation);
    PHY(Write,43)(2,1,transmit);
    PHY(Write,43)(3,1,coarse);
    return PHY(Write,43)(3,2,fine);
}

u32 set_ana_inf_tx_scale(u32 scale)
{
    typedef u32 (*MaskedWrite)(u32,u32,u32,u32,u32,u32);
    const u32 limited=scale<64?scale:63;
    PHY(MaskedWrite,39)(0x77,0,9,7,0,scale<64?0:(63-scale)&255);
    return limited;
}

/* rom_rfcal_rxiq_set_reg (40008264). Sign/magnitude mode narrows a
 * negated input to signed8 before clamping; retain that ROM edge case.
 * Mode0 must leave the caller's sign byte untouched. */
s32 rfcal_rxiq_set_reg(s32 input,u8 *sign,u32 gain,u32 mode)
{
    typedef u32 (*MaskedWrite)(u32,u32,u32,u32,u32,u32);
    const s32 limit=gain?15:31;
    s32 magnitude;u32 negative=0;
    if(mode) {
        negative=input<0;
        magnitude=negative?(s8)(0u-(u32)input):input;
        *sign=(u8)negative;
        if(magnitude>limit)magnitude=limit;
        magnitude=(s8)magnitude;
        const u32 bit=gain?5:3;
        PHY(MaskedWrite,39)(0x77,0,24,bit,bit,negative);
    } else {
        magnitude=input>limit?limit:input<-limit?-limit:input;
        magnitude=(s8)magnitude;
    }
    if(gain)PHY(MaskedWrite,39)(0x77,0,25,4,0,(u32)magnitude&31);
    else {
        PHY(MaskedWrite,39)(0x77,0,25,7,5,((u32)magnitude>>3)&7);
        PHY(MaskedWrite,39)(0x77,0,26,2,0,(u32)magnitude&7);
    }
    return (negative&mode)?(s8)(0u-(u32)magnitude):magnitude;
}

s32 mhz2ieee(u32 frequency,u32 flags)
{
    if(frequency==2484)return 14;
    if(frequency<=2483)return (s8)((Divide)0x4000dc88)((s32)(frequency-2407),5);
    if(!(flags&128))return -1;
    return (s8)(((Divide)0x4000dc88)((s32)(frequency-2512),20)+15);
}
