    // ; Make temporary copies of parameters that change
	// ;

    // mov		edx,work.pu.current
    edx.v = work.pu.current;
    // mov		esi,work.pu.grad_x
    esi.v = work.pu.grad_x;

    if (udirn == eScan_direction_i) {
        // mov		ebx,work.pq.current
        ebx.v = work.pq.current;
        // mov		ecx,work.pq.grad_x
        ecx.v = work.pq.grad_x;
        // sub		edx,ebx				; Move error into the range -1..0
        edx.v -= ebx.v;
        // sub		esi,ecx
        esi.v -= ecx.v;
    }

     // mov		ebp,work.pv.current
    ebp.v = work.pv.current;
    // mov		edi,work.pv.grad_x
    edi.v = work.pv.grad_x;

    // ifidni <vdirn>,<i>
    if (vdirn == eScan_direction_i) {
        // ifdifi <udirn>,<i>
        if (udirn != eScan_direction_i) {
            // mov		ebx,work.pq.current
            ebx.v = work.pq.current;
            // mov		ecx,work.pq.grad_x
            ecx.v = work.pq.grad_x;
        }

        // sub		ebp,ebx				; Move error into the range -1..0
        ebp.v -= ebx.v;
        // sub		edi,ecx
        edi.v -= ecx.v;

    }

    // mov		work.tsl.u_numerator, edx
    work.tsl.u_numerator = edx.v;
    // mov		work.tsl.du_numerator, esi
    work.tsl.du_numerator = esi.v;
    // mov		work.tsl.v_numerator, ebp
    work.tsl.v_numerator = ebp.v;
    // mov		work.tsl.dv_numerator, edi
    work.tsl.dv_numerator = edi.v;
    // mov		esi,work.texture.base
    esi.ptr_v = work.texture.base;
    // mov		eax,work.tsl.source
    eax.v = work.tsl.source;
    // mov		edi,work.tsl.start
    edi.ptr_v = work.tsl.start;
    // mov		ebp,work.tsl.zstart
    ebp.ptr_v = work.tsl.zstart;
    // mov		ebx,work_pz_current
    ebx.v = work_pz_current;
    // mov		edx,work.pq.current
    edx.v = work.pq.current;
    // ror		ebx,16					; Swap z words
    ROR16(ebx);
    // mov		work.tsl.denominator,edx
    work.tsl.denominator = edx.v;
    // mov		work.tsl.z,ebx
    work.tsl.z = ebx.v;
    // mov		work.tsl.dest,edi
    work.tsl.dest = edi.ptr_v;

next_pixel:
	// ; Texel fetch and store section
	// ;
	// ; eax = source offset
	// ; ebx = new z value
	// ; ecx = texel
	// ; edx = old z value, shade table
	// ; esi = texture base
	// ; edi = dest
	// ; ebp = zdest

	// ; Perform z buffer test and get texel
	// ;

    // mov		dl,[ebp]
    edx.short_low = *ebp.ptr_16;
    // mov		cl,[eax+esi]
    ecx.l = esi.ptr_8[eax.v];

    // mov		dh,[ebp+1]
    // no-op - already read both depth bytes
    // mov		edi,work.tsl.dest
    edi.ptr_8 = (uint8_t*)work.tsl.dest;

    // cmp		bx,dx
    // ja		nodraw
    if (ebx.short_low > edx.short_low) {
        goto nodraw;
    }

	// ; Test for transparency
	// ;
    // test	cl,cl
    // jz		nodraw
    if (ecx.l == 0) {
        goto nodraw;
    }

    // ifidni <fogging>,<F>
    if (fogging == eFog_yes) {
        // ifidni <blend>,<B>
        if (blend == eBlend_yes) {
            // ; Look texel up in fog table + blend table, store texel
            // not implemented
            BrAbort();
        } else {
            // ; Look texel up in fog table, store texel and z
            // not implemented
            BrAbort();
        }
    } else if (blend == eBlend_yes) {
        // ; Look texel up in blend table, store texel
        // ;
        // and     ecx,0ffh
        ecx.v &= 0xff;
        // mov     edx,work.blend_table
        edx.ptr_8 = work.blend_table;
        // mov     ch,[edi]
        ecx.h = *edi.ptr_8;
        // ;AGI stall
        // mov     cl,[edx+ecx]
        ecx.l = edx.ptr_8[ecx.v];
        // mov     [edi],cl
        *edi.ptr_8 = ecx.l;

    } else {
        // ; Store texel and z
	    // ;
        // mov     [ebp],bx
        *ebp.ptr_16 = ebx.short_low;
        // mov     [edi],cl
        *edi.ptr_8 = ecx.l;
    }

nodraw:

	// ; Linear interpolation section
	// ;
	// ; eax =
	// ; ebx = z
	// ; ecx = dz
	// ; edx =
	// ; esi =
	// ; edi = dest
	// ; ebp = zdest

	// ; Prepare source offset for modification
	// ;

    // pre
    eax.v <<= sized_params->pre;
    // mov		ecx,work.tsl._end
    ecx.ptr_v = work.tsl.end;
    // ; Update destinations and check for end of scan
    // ;
    // inc_&dirn	edi
    INC_D(edi.ptr_8, dirn);
    // add_&dirn	ebp,2
    ADD_D(ebp.ptr_8, 2, dirn);

    // cmp		edi,ecx
    // jg_&dirn    ScanlineRender_ZPT&fogging&&blend&_I8_D16_&size&_&dirn&_done
    if (dirn == DIR_F && edi.v > ecx.v || dirn == DIR_B && edi.v < ecx.v) {
        return;
    }

    // ; Interpolate z
    // ;
    // mov		ecx,work.tsl.dz
    ecx.v = work.tsl.dz;
    // mov		work.tsl.dest,edi
    work.tsl.dest = edi.ptr_v;
    // add_&dirn	ebx,ecx
    ADD_SET_CF_D(ebx.v, ecx.v, dirn);
    // mov		work.tsl.zdest,ebp
    work.tsl.zdest = ebp.ptr_v;
    // adc_&dirn	ebx,0		; carry into integer part of z
    ADC_D(ebx.v, 0, dirn);

    // ; Perspective interpolation section
	// ;
	// ; eax = source offset
	// ; ebx = u
	// ; ecx = v
	// ; edx = q
	// ; esi =
	// ; edi = du,dv
	// ; ebp = dq
	// ;

    // mov		edx,work.tsl.denominator
    edx.v = work.tsl.denominator;
    // mov		work.tsl.z,ebx
    work.tsl.z = ebx.v;
    // mov		ebp,work.tsl.ddenominator
    ebp.v = work.tsl.ddenominator;
    // mov		ebx,work.tsl.u_numerator
    ebx.v = work.tsl.u_numerator;
    // mov		edi,work.tsl.du_numerator
    edi.v = work.tsl.du_numerator;
    // ; Interpolate u numerator and denominator
    // ;
    // add_&dirn	edx,ebp
    ADD_D(edx.v, ebp.v, dirn);
    // add_&dirn	ebx,edi
    ADD_D(ebx.v, edi.v, dirn);
    // mov		ecx,work.tsl.v_numerator
    ecx.v = work.tsl.v_numerator;

    // ifidni <udirn>,<b>
    if (udirn == eScan_direction_b) {

        // ; Check for u error going outside range 0..1
        // ;
        // jge		nodecu
        if (ebx.int_val >= 0) {
            goto nodecu;
        }
        // ; Adjust u downward
        // ;
deculoop:
        // decu
        eax.l -= sized_params->decu;
        // add		edi,ebp
        edi.v += ebp.v;
        // add		ebx,edx
        ebx.v += edx.v;
        // jl		deculoop
        if (ebx.int_val < 0) {
            goto deculoop;
        }
        // mov		work.tsl.du_numerator,edi
        work.tsl.du_numerator = edi.v;
        // jmp		doneu
        goto doneu;
nodecu:
        // cmp		ebx,edx
        // jl		doneu
        if (ebx.int_val < edx.int_val) {
            goto doneu;
        }
        // ; Adjust u upward
        // ;
inculoop:
        // incu
        eax.l += sized_params->incu;
        // sub		edi,ebp
        edi.v -= ebp.v;
        // sub		ebx,edx
        ebx.v -= edx.v;
        // cmp		ebx,edx
        // jge		inculoop
        if (ebx.int_val >= edx.int_val) {
            goto inculoop;
        }
        // mov		work.tsl.du_numerator,edi
        work.tsl.du_numerator = edi.v;
        // vslot
        // no op

    } else {

        // ; Check for u error going outside range 0..1
	    // ;
        // jl_&udirn	doneu
        if (udirn == eScan_direction_i && ebx.int_val < 0) {
            goto doneu;
        } else if (udirn == eScan_direction_b && ebx.int_val > 0) {
            goto doneu;
        } else if (udirn == eScan_direction_d && ebx.int_val >= 0) {
            goto doneu;
        }

        // ; Adjust u
	    // ;
stepuloop:
        // ifidni <udirn>,<i>
        // incu
        if (udirn == eScan_direction_i) {
            eax.l += sized_params->incu;
        }
        // else
		// decu
        else {
            eax.l -= sized_params->decu;
        }
        // endif

        // sub_&udirn	edi,ebp
        // sub_&udirn	ebx,edx
        if (udirn == eScan_direction_i) {
            edi.v -= ebp.v;
            SUB_AND_SET_CF(ebx.v, edx.v);
        } else if (udirn == eScan_direction_b) {
            edi.v += ebp.v;
            ADD_AND_SET_CF(ebx.v, edx.v);
        } else if (udirn == eScan_direction_d) {
            edi.v += ebp.v;
            ADD_AND_SET_CF(ebx.v, edx.v);
        }

        // jge_&udirn	stepuloop
        if (udirn == eScan_direction_i && ebx.int_val >= 0) {
            goto stepuloop;
        } else if (udirn == eScan_direction_b && ebx.int_val <= 0) {
            goto stepuloop;
        } else if (udirn == eScan_direction_d && x86_state.cf == 0) {
            goto stepuloop;
        }

		// mov		work.tsl.du_numerator,edi
        work.tsl.du_numerator = edi.v;
		// vslot

    }


doneu:
    // mov		edi,work.tsl.dv_numerator
    edi.v = work.tsl.dv_numerator;
    // mov		work.tsl.u_numerator,ebx
    work.tsl.u_numerator = ebx.v;
    // ; Interpolate v numerator
    // ;
    // add_&dirn	ecx,edi
    ADD_D(ecx.v, edi.v, dirn);
    // mov		work.tsl.denominator,edx
    work.tsl.denominator = edx.v;


    // ifidni <vdirn>,<b>
    if (vdirn == eScan_direction_b) {
        // ; Check for v error going outside range 0..1
        // ;
        // uslot
        // no-op
        // jge		nodecv
        if (ecx.int_val >= 0) {
            goto nodecv;
        }
        // ; Adjust v downward
        // ;
decvloop:
        // decv
        eax.h -= sized_params->decv;
        // add		edi,ebp
        edi.v += ebp.v;
        // add		ecx,edx
        ecx.v += edx.v;
        // jl		decvloop
        if (ecx.int_val < 0) {
            goto decvloop;
        }
        // mov		work.tsl.dv_numerator,edi
        work.tsl.dv_numerator = edi.v;
        // jmp		donev
        goto donev;
nodecv:
        // cmp		ecx,edx
        // jl		donev
        if (ecx.int_val < edx.int_val) {
            goto donev;
        }
        // ; Adjust v upward
        // ;
incvloop:
        // incv
        eax.h += sized_params->incv;
        // sub		edi,ebp
        edi.v -= ebp.v;
        // sub		ecx,edx
        ecx.v -= edx.v;
        // cmp		ecx,edx
        // jge		incvloop
        if (ecx.int_val >= edx.int_val) {
            goto incvloop;
        }
        // mov		work.tsl.dv_numerator,edi
        work.tsl.dv_numerator = edi.v;
        // vslot
        // no-op
    } else {
        // ; Check for v error going outside range 0..1
	    // ;
        // uslot
		// jl_&vdirn	donev
        if (vdirn == eScan_direction_i && ecx.int_val < 0) {
            goto donev;
        } else if (vdirn == eScan_direction_b && ecx.int_val > 0) {
            goto donev;
        } else if (vdirn == eScan_direction_d && ecx.int_val >= 0) {
            goto donev;
        }

        // ; Adjust v
        // ;
stepvloop:

        // ifidni <vdirn>,<i>
        //         incv
        // else
        //         decv
        // endif
        if (vdirn == eScan_direction_i) {
            eax.h += sized_params->incv;
        } else {
            eax.h -= sized_params->decv;
        }

        // sub_&vdirn	edi,ebp
        // sub_&vdirn	ecx,edx
        // jge_&vdirn	stepvloop
        if (vdirn == eScan_direction_i) {
            edi.v -= ebp.v;
            SUB_AND_SET_CF(ecx.v, edx.v);
            if (ecx.int_val >= 0) {
                goto stepvloop;
            }
        } else if (vdirn == eScan_direction_b) {
            edi.v += ebp.v;
            ADD_AND_SET_CF(ecx.v, edx.v);
            if (ecx.int_val <= 0) {
                goto stepvloop;
            }
        } else if (vdirn == eScan_direction_d) {
            edi.v += ebp.v;
            ADD_AND_SET_CF(ecx.v, edx.v);
            if (x86_state.cf == 0) {
                goto stepvloop;
            }
        }

		// mov		work.tsl.dv_numerator,edi
        work.tsl.dv_numerator = edi.v;
		// vslot
        // no-op
    }

donev:

	// ; Fix wrapping of source offset after modification
	// ;
    // post1
    eax.v >>= sized_params->post1;
    // mov	work.tsl.v_numerator,ecx
    work.tsl.v_numerator = ecx.v;

    // post2
    eax.v &= sized_params->post2;
    // mov		ebp,work.tsl.zdest
    ebp.ptr_v = work.tsl.zdest;

    // mov		ebx,work.tsl.z
    ebx.v = work.tsl.z;
    // jmp		next_pixel
    goto next_pixel;
