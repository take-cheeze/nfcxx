# the V extension, which `.option arch, +v` in front of all code allows
	.option arch, +v
	.text
	.globl	f
f:
	vsetivli	zero, 1, e8, mf8, tu, mu
	vsetivli	zero, 1, e8, mf4, tu, ma
	vsetivli	zero, 1, e8, mf2, tu, mu
	vsetivli	zero, 1, e8, m1, tu, ma
	vsetivli	zero, 1, e8, m2, tu, mu
	vsetivli	zero, 1, e8, m4, tu, ma
	vsetivli	zero, 1, e8, m8, tu, mu
	vsetivli	zero, 10, e16, mf8, ta, mu
	vsetivli	zero, 10, e16, mf4, ta, ma
	vsetivli	zero, 10, e16, mf2, ta, mu
	vsetivli	zero, 10, e16, m1, ta, ma
	vsetivli	zero, 10, e16, m2, ta, mu
	vsetivli	zero, 10, e16, m4, ta, ma
	vsetivli	zero, 10, e16, m8, ta, mu
	vsetivli	zero, 19, e32, mf4, tu, ma
	vsetivli	zero, 19, e32, mf2, tu, mu
	vsetivli	zero, 19, e32, m1, tu, ma
	vsetivli	zero, 19, e32, m2, tu, mu
	vsetivli	zero, 19, e32, m4, tu, ma
	vsetivli	zero, 19, e32, m8, tu, mu
	vsetivli	zero, 28, e64, mf2, ta, mu
	vsetivli	zero, 28, e64, m1, ta, ma
	vsetivli	zero, 28, e64, m2, ta, mu
	vsetivli	zero, 28, e64, m4, ta, ma
	vsetivli	zero, 28, e64, m8, ta, mu
	vsetvli	t0, a0, e32, m1, ta, ma
	vsetvli	zero, zero, e64, m2, ta, ma
	vle8.v	v2, (a0)
	vle8.v	v31, (t6), v0.t
	vse8.v	v3, 0(s0)
	vse8.v	v4, (sp), v0.t
	vlse8.v	v5, (a5), t6
	vsse8.v	v6, (a6), zero, v0.t
	vle16.v	v2, (a0)
	vle16.v	v31, (t6), v0.t
	vse16.v	v3, 0(s0)
	vse16.v	v4, (sp), v0.t
	vlse16.v	v5, (a5), t6
	vsse16.v	v6, (a6), zero, v0.t
	vle32.v	v2, (a0)
	vle32.v	v31, (t6), v0.t
	vse32.v	v3, 0(s0)
	vse32.v	v4, (sp), v0.t
	vlse32.v	v5, (a5), t6
	vsse32.v	v6, (a6), zero, v0.t
	vle64.v	v2, (a0)
	vle64.v	v31, (t6), v0.t
	vse64.v	v3, 0(s0)
	vse64.v	v4, (sp), v0.t
	vlse64.v	v5, (a5), t6
	vsse64.v	v6, (a6), zero, v0.t
	vadd.vv	v5, v15, v14
	vadd.vx	v6, v16, a2
	vadd.vi	v7, v17, -16, v0.t
	vsub.vv	v8, v18, v17
	vsub.vx	v9, v19, a5
	vrsub.vx	v10, v20, a6, v0.t
	vrsub.vi	v11, v14, -16
	vminu.vv	v12, v15, v21
	vminu.vx	v4, v16, a1, v0.t
	vmin.vv	v5, v17, v23
	vmin.vx	v6, v18, a3
	vmaxu.vv	v7, v19, v25, v0.t
	vmaxu.vx	v8, v20, a5
	vmax.vv	v9, v14, v27
	vmax.vx	v10, v15, a7, v0.t
	vand.vv	v11, v16, v29
	vand.vx	v12, v17, a1
	vand.vi	v4, v18, 15, v0.t
	vor.vv	v5, v19, v13
	vor.vx	v6, v20, a4
	vor.vi	v7, v14, -16, v0.t
	vxor.vv	v8, v15, v16
	vxor.vx	v9, v16, a7
	vxor.vi	v10, v17, 15, v0.t
	vrgather.vv	v11, v18, v19
	vrgather.vx	v12, v19, a2
	vrgather.vi	v4, v20, 31, v0.t
	vslideup.vx	v5, v14, a4
	vslideup.vi	v6, v15, 31
	vslidedown.vx	v7, v16, a6, v0.t
	vslidedown.vi	v8, v17, 31
	vmseq.vv	v9, v18, v26
	vmseq.vx	v10, v19, a1, v0.t
	vmseq.vi	v11, v20, 15
	vmsne.vv	v12, v14, v29
	vmsne.vx	v4, v15, a4, v0.t
	vmsne.vi	v5, v16, -16
	vmsltu.vv	v6, v17, v13
	vmsltu.vx	v7, v18, a7, v0.t
	vmslt.vv	v8, v19, v15
	vmslt.vx	v9, v20, a1
	vmsleu.vv	v10, v14, v17, v0.t
	vmsleu.vx	v11, v15, a3
	vmsleu.vi	v12, v16, 15
	vmsle.vv	v4, v17, v20, v0.t
	vmsle.vx	v5, v18, a6
	vmsle.vi	v6, v19, -16
	vmsgtu.vx	v7, v20, a0, v0.t
	vmsgtu.vi	v8, v14, -16
	vmsgt.vx	v9, v15, a2
	vmsgt.vi	v10, v16, -16, v0.t
	vsll.vv	v11, v17, v27
	vsll.vx	v12, v18, a5
	vsll.vi	v4, v19, 0, v0.t
	vsrl.vv	v5, v20, v30
	vsrl.vx	v6, v14, a0
	vsrl.vi	v7, v15, 31, v0.t
	vsra.vv	v8, v16, v14
	vsra.vx	v9, v17, a3
	vsra.vi	v10, v18, 0, v0.t
	vnsrl.wv	v11, v19, v17
	vnsrl.wx	v12, v20, a6
	vnsrl.wi	v4, v14, 31, v0.t
	vnsra.wv	v5, v15, v20
	vnsra.wx	v6, v16, a1
	vnsra.wi	v7, v17, 0, v0.t
	vfadd.vv	v8, v18, v23
	vfadd.vf	v9, v19, fa4
	vfsub.vv	v10, v20, v25, v0.t
	vfsub.vf	v11, v14, fa6
	vfmin.vv	v12, v15, v27
	vfmin.vf	v4, v16, fa0, v0.t
	vfmax.vv	v5, v17, v29
	vfmax.vf	v6, v18, fa2
	vfdiv.vv	v7, v19, v31, v0.t
	vfdiv.vf	v8, v20, fa4
	vfmul.vv	v9, v14, v14
	vfmul.vf	v10, v15, fa6, v0.t
	vmfeq.vv	v11, v16, v16
	vmfeq.vf	v12, v17, fa0
	vmfle.vv	v4, v18, v18, v0.t
	vmfle.vf	v5, v19, fa2
	vmflt.vv	v6, v20, v20
	vmflt.vf	v7, v14, fa4, v0.t
	vmfne.vv	v8, v15, v22
	vmfne.vf	v9, v16, fa6
	vmul.vv	v10, v17, v24, v0.t
	vmul.vx	v11, v18, a0
	vmand.mm	v0, v0, v1
	vmor.mm	v0, v0, v1
	vmxor.mm	v0, v0, v1
	vzext.vf8	v2, v9
	vsext.vf8	v3, v10, v0.t
	vzext.vf4	v4, v11
	vsext.vf4	v5, v12
	vzext.vf2	v6, v13
	vsext.vf2	v2, v14, v0.t
	vfcvt.xu.f.v	v3, v15
	vfcvt.x.f.v	v4, v16
	vfcvt.f.xu.v	v5, v17
	vfcvt.f.x.v	v6, v18, v0.t
	vfcvt.rtz.xu.f.v	v2, v19
	vfcvt.rtz.x.f.v	v3, v20
	vfwcvt.f.xu.v	v4, v21
	vfwcvt.f.x.v	v5, v22, v0.t
	vfwcvt.f.f.v	v6, v23
	vfwcvt.rtz.xu.f.v	v2, v24
	vfwcvt.rtz.x.f.v	v3, v25
	vfncvt.f.xu.w	v4, v26, v0.t
	vfncvt.f.x.w	v5, v27
	vfncvt.f.f.w	v6, v28
	vfncvt.rtz.xu.f.w	v2, v29
	vfncvt.rtz.x.f.w	v3, v30, v0.t
	vfsqrt.v	v4, v31
	vid.v	v1
	vid.v	v7, v0.t
	vmv1r.v	v2, v31
	vmerge.vvm	v3, v4, v5, v0
	vmerge.vxm	v3, v4, a5, v0
	vmerge.vim	v3, v3, -1, v0
	vfmerge.vfm	v3, v4, fa5, v0
	vmv.v.v	v8, v9
	vmv.v.x	v8, t6
	vmv.v.i	v8, -16
	vfmv.v.f	v8, ft0
	vmv.s.x	v8, a0
	vfmv.s.f	v8, fs0
	vmv.x.s	a0, v8
	vfmv.f.s	fa0, v8
	ret
