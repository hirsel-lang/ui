// Generated from web/shaders/post.hirsel by node build-post.mjs
struct HVertexOutput {
    @location(0) a27: vec2<f32>,
    @builtin(position) a39: vec4<f32>,
}
@vertex fn vs_main(@builtin(vertex_index) v1: u32) -> HVertexOutput {
    var dst: HVertexOutput;
    let v2 = 1u;
    let v3 = v1 == v2;
    let v4 = bitcast<f32>(0u);
    var v5 = v4;
    if (v3) {
        let v7 = bitcast<f32>(1073741824u);
        v5 = v7;
    } else {
        let v10 = bitcast<f32>(0u);
        v5 = v10;
    }
    let v13 = v5;
    let v14 = 2u;
    let v15 = v1 == v14;
    let v16 = bitcast<f32>(0u);
    var v17 = v16;
    if (v15) {
        let v19 = bitcast<f32>(1073741824u);
        v17 = v19;
    } else {
        let v22 = bitcast<f32>(0u);
        v17 = v22;
    }
    let v25 = v17;
    let v26 = vec2<f32>(v13, v25);
    dst.a27 = v26;
    let v28 = bitcast<f32>(1073741824u);
    let v29 = v13 * v28;
    let v30 = bitcast<f32>(1065353216u);
    let v31 = v29 - v30;
    let v32 = bitcast<f32>(1065353216u);
    let v33 = bitcast<f32>(1073741824u);
    let v34 = v25 * v33;
    let v35 = v32 - v34;
    let v36 = bitcast<f32>(0u);
    let v37 = bitcast<f32>(1065353216u);
    let v38 = vec4<f32>(v31, v35, v36, v37);
    dst.a39 = v38;
    return dst;
}

struct HParams {
    w0: u32,
    w1: u32,
    w2: u32,
    w3: u32,
    w4: u32,
    w5: u32,
    w6: u32,
    w7: u32,
    w8: u32,
    w9: u32,
    w10: u32,
    w11: u32,
    w12: u32,
    w13: u32,
    w14: u32,
    w15: u32,
    w16: u32,
    w17: u32,
    w18: u32,
    w19: u32,
    w20: u32,
    w21: u32,
    w22: u32,
}
@group(1) @binding(0) var<storage, read> hPush: HParams;
@group(0) @binding(0) var hRes0: texture_2d<f32>;
@group(0) @binding(1) var hRes1: sampler;
struct HFragmentOutput {
    @location(0) a433: vec4<f32>,
}
@fragment fn fs_main(@location(0) v1: vec2<f32>, @builtin(position) v43: vec4<f32>) -> HFragmentOutput {
    var dst: HFragmentOutput;
    let v2 = hPush.w0;
    let v3 = hPush.w1;
    let v4 = hPush.w2;
    let v5 = bitcast<f32>(v4);
    let v6 = hPush.w3;
    let v7 = bitcast<f32>(v6);
    let v8 = hPush.w4;
    let v9 = bitcast<f32>(v8);
    let v10 = hPush.w5;
    let v11 = bitcast<f32>(v10);
    let v12 = hPush.w6;
    let v13 = bitcast<f32>(v12);
    let v14 = hPush.w7;
    let v15 = bitcast<f32>(v14);
    let v16 = hPush.w8;
    let v17 = bitcast<f32>(v16);
    let v18 = hPush.w9;
    let v19 = bitcast<f32>(v18);
    let v20 = hPush.w10;
    let v21 = bitcast<f32>(v20);
    let v22 = hPush.w11;
    let v23 = bitcast<f32>(v22);
    let v24 = hPush.w12;
    let v25 = bitcast<f32>(v24);
    let v26 = hPush.w13;
    let v27 = bitcast<f32>(v26);
    let v28 = hPush.w14;
    let v29 = bitcast<f32>(v28);
    let v30 = hPush.w15;
    let v31 = bitcast<f32>(v30);
    let v32 = hPush.w16;
    let v33 = bitcast<f32>(v32);
    let v34 = hPush.w17;
    let v35 = bitcast<f32>(v34);
    let v36 = hPush.w18;
    let v37 = bitcast<f32>(v36);
    let v38 = hPush.w19;
    let v39 = bitcast<f32>(v38);
    let v40 = hPush.w20;
    let v41 = hPush.w21;
    let v42 = hPush.w22;
    let v44 = bitcast<f32>(0u);
    let v45 = bitcast<f32>(0u);
    let v46 = bitcast<f32>(0u);
    let v47 = bitcast<f32>(0u);
    let v48 = vec4<f32>(v44, v45, v46, v47);
    var v49 = v48;
    let v50 = 2u;
    let v51 = v40 == v50;
    if (v51) {
        let v53 = bitcast<f32>(0u);
        let v54 = textureSampleLevel(hRes0, hRes1, v1, v53);
        let v55 = bitcast<f32>(0u);
        let v56 = bitcast<f32>(1065353216u);
        let v57 = clamp(v39, v55, v56);
        let v58 = v54[0];
        let v59 = v58 * v57;
        let v60 = v54[1];
        let v61 = v60 * v57;
        let v62 = v54[2];
        let v63 = v62 * v57;
        let v64 = v54[3];
        let v65 = v64 * v57;
        let v66 = vec4<f32>(v59, v61, v63, v65);
        v49 = v66;
    } else {
        let v69 = 0u;
        let v70 = v40 == v69;
        let v71 = bitcast<f32>(1065353216u);
        var v72 = v71;
        let v73 = v43[0];
        let v74 = v73 + v33;
        let v75 = v43[1];
        let v76 = v75 + v35;
        let v77 = vec2<f32>(v74, v76);
        var v78 = v77;
        let v79 = !(v70);
        if (v79) {
            let v81 = v43[0];
            let v82 = v81 - v33;
            let v83 = v43[1];
            let v84 = v83 - v35;
            let v85 = vec2<f32>(v82, v84);
            v78 = v85;
            let v87 = vec4<f32>(v9, v11, v13, v15);
            let v88 = vec4<f32>(v17, v19, v21, v23);
            let v89 = vec4<f32>(v25, v27, v29, v31);
            let v90 = v43[0];
            let v91 = v90 / v37;
            let v92 = v43[1];
            let v93 = v92 / v37;
            let v94 = v87[2];
            let v95 = bitcast<f32>(1056964608u);
            let v96 = v94 * v95;
            let v97 = v87[3];
            let v98 = bitcast<f32>(1056964608u);
            let v99 = v97 * v98;
            let v100 = v87[0];
            let v101 = v100 + v96;
            let v102 = v91 - v101;
            let v103 = v87[1];
            let v104 = v103 + v99;
            let v105 = v93 - v104;
            let v106 = bitcast<f32>(0u);
            let v107 = v105 < v106;
            let v108 = bitcast<f32>(0u);
            let v109 = v102 < v108;
            let v110 = bitcast<f32>(0u);
            var v111 = v110;
            if (v109) {
                let v113 = bitcast<f32>(0u);
                var v114 = v113;
                if (v107) {
                    let v116 = v88[0];
                    v114 = v116;
                } else {
                    let v119 = v88[3];
                    v114 = v119;
                }
                let v122 = v114;
                v111 = v122;
            } else {
                let v125 = bitcast<f32>(0u);
                var v126 = v125;
                if (v107) {
                    let v128 = v88[1];
                    v126 = v128;
                } else {
                    let v131 = v88[2];
                    v126 = v131;
                }
                let v134 = v126;
                v111 = v134;
            }
            let v137 = v111;
            let v138 = abs(v137);
            let v139 = min(v96, v99);
            let v140 = min(v138, v139);
            let v141 = abs(v102);
            let v142 = v141 - v96;
            let v143 = v142 + v140;
            let v144 = abs(v105);
            let v145 = v144 - v99;
            let v146 = v145 + v140;
            let v147 = bitcast<f32>(0u);
            let v148 = max(v143, v147);
            let v149 = bitcast<f32>(0u);
            let v150 = max(v146, v149);
            let v151 = bitcast<f32>(0u);
            let v152 = v137 < v151;
            var v153 = v152;
            if (v152) {
                let v155 = bitcast<f32>(0u);
                let v156 = v140 > v155;
                v153 = v156;
            }
            let v159 = v153;
            let v160 = bitcast<f32>(0u);
            var v161 = v160;
            if (v159) {
                let v163 = v148 * v148;
                let v164 = v163 * v148;
                let v165 = v150 * v150;
                let v166 = v165 * v150;
                let v167 = v164 + v166;
                let v168 = bitcast<f32>(1051372203u);
                let v169 = pow(v167, v168);
                v161 = v169;
            } else {
                let v172 = vec2<f32>(v148, v150);
                let v173 = length(v172);
                v161 = v173;
            }
            let v176 = v161;
            let v177 = max(v143, v146);
            let v178 = bitcast<f32>(0u);
            let v179 = min(v177, v178);
            let v180 = v176 + v179;
            let v181 = v180 - v140;
            let v182 = bitcast<f32>(1056964608u);
            let v183 = bitcast<f32>(1048576000u);
            let v184 = max(v37, v183);
            let v185 = v181 * v184;
            let v186 = v182 - v185;
            let v187 = bitcast<f32>(0u);
            let v188 = bitcast<f32>(1065353216u);
            let v189 = clamp(v186, v187, v188);
            var v190 = v189;
            let v191 = 0u;
            let v192 = v42 != v191;
            if (v192) {
                let v194 = 4u;
                let v195 = 7u;
                let v196 = 4u;
                let v197 = v42 >> v196;
                let v198 = 127u;
                let v199 = v197 & v198;
                let v200 = f32(v199);
                let v201 = bitcast<f32>(1056964608u);
                let v202 = v200 * v201;
                let v203 = 11u;
                let v204 = 7u;
                let v205 = 11u;
                let v206 = v42 >> v205;
                let v207 = 127u;
                let v208 = v206 & v207;
                let v209 = f32(v208);
                let v210 = bitcast<f32>(1056964608u);
                let v211 = v209 * v210;
                let v212 = 18u;
                let v213 = 7u;
                let v214 = 18u;
                let v215 = v42 >> v214;
                let v216 = 127u;
                let v217 = v215 & v216;
                let v218 = f32(v217);
                let v219 = bitcast<f32>(1056964608u);
                let v220 = v218 * v219;
                let v221 = 25u;
                let v222 = 7u;
                let v223 = 25u;
                let v224 = v42 >> v223;
                let v225 = 127u;
                let v226 = v224 & v225;
                let v227 = f32(v226);
                let v228 = bitcast<f32>(1056964608u);
                let v229 = v227 * v228;
                let v230 = vec4<f32>(v202, v211, v220, v229);
                let v231 = v89[2];
                let v232 = v89[0];
                let v233 = v231 - v232;
                let v234 = bitcast<f32>(1056964608u);
                let v235 = v233 * v234;
                let v236 = v89[3];
                let v237 = v89[1];
                let v238 = v236 - v237;
                let v239 = bitcast<f32>(1056964608u);
                let v240 = v238 * v239;
                let v241 = v89[0];
                let v242 = v91 - v241;
                let v243 = v242 - v235;
                let v244 = v89[1];
                let v245 = v93 - v244;
                let v246 = v245 - v240;
                let v247 = bitcast<f32>(0u);
                let v248 = v246 < v247;
                let v249 = bitcast<f32>(0u);
                let v250 = v243 < v249;
                let v251 = bitcast<f32>(0u);
                var v252 = v251;
                if (v250) {
                    let v254 = bitcast<f32>(0u);
                    var v255 = v254;
                    if (v248) {
                        let v257 = v230[0];
                        v255 = v257;
                    } else {
                        let v260 = v230[3];
                        v255 = v260;
                    }
                    let v263 = v255;
                    v252 = v263;
                } else {
                    let v266 = bitcast<f32>(0u);
                    var v267 = v266;
                    if (v248) {
                        let v269 = v230[1];
                        v267 = v269;
                    } else {
                        let v272 = v230[2];
                        v267 = v272;
                    }
                    let v275 = v267;
                    v252 = v275;
                }
                let v278 = v252;
                let v279 = abs(v278);
                let v280 = min(v235, v240);
                let v281 = min(v279, v280);
                let v282 = abs(v243);
                let v283 = v282 - v235;
                let v284 = v283 + v281;
                let v285 = abs(v246);
                let v286 = v285 - v240;
                let v287 = v286 + v281;
                let v288 = bitcast<f32>(0u);
                let v289 = max(v284, v288);
                let v290 = bitcast<f32>(0u);
                let v291 = max(v287, v290);
                let v292 = bitcast<f32>(0u);
                let v293 = v278 < v292;
                var v294 = v293;
                if (v293) {
                    let v296 = bitcast<f32>(0u);
                    let v297 = v281 > v296;
                    v294 = v297;
                }
                let v300 = v294;
                let v301 = bitcast<f32>(0u);
                var v302 = v301;
                if (v300) {
                    let v304 = v289 * v289;
                    let v305 = v304 * v289;
                    let v306 = v291 * v291;
                    let v307 = v306 * v291;
                    let v308 = v305 + v307;
                    let v309 = bitcast<f32>(1051372203u);
                    let v310 = pow(v308, v309);
                    v302 = v310;
                } else {
                    let v313 = vec2<f32>(v289, v291);
                    let v314 = length(v313);
                    v302 = v314;
                }
                let v317 = v302;
                let v318 = max(v284, v287);
                let v319 = bitcast<f32>(0u);
                let v320 = min(v318, v319);
                let v321 = v317 + v320;
                let v322 = v321 - v281;
                let v323 = v190;
                let v324 = bitcast<f32>(1056964608u);
                let v325 = v322 * v37;
                let v326 = v324 - v325;
                let v327 = bitcast<f32>(0u);
                let v328 = bitcast<f32>(1065353216u);
                let v329 = clamp(v326, v327, v328);
                let v330 = v323 * v329;
                v190 = v330;
            }
            let v333 = v190;
            v72 = v333;
        }
        let v336 = v72;
        let v337 = bitcast<f32>(953267991u);
        let v338 = v336 > v337;
        if (v338) {
            let v340 = vec2<f32>(v5, v7);
            let v341 = v78;
            let v342 = v72;
            let v343 = v41 + v41;
            let v344 = bitcast<f32>(0u);
            var v345 = v344;
            let v346 = bitcast<f32>(0u);
            var v347 = v346;
            let v348 = bitcast<f32>(0u);
            var v349 = v348;
            let v350 = 0u;
            var v351 = v350;
            loop {
                let v353 = v351;
                let v354 = 33u;
                let v355 = v353 < v354;
                let v356 = !(v355);
                if (v356) { break; }
                let v358 = v351;
                let v359 = v358 > v343;
                if (v359) {
                    let v361 = 1u;
                    let v362 = 0u;
                    let v363 = bitcast<u32>(v362);
                    let v364 = v361 != v363;
                    if (v364) { break; }
                }
                let v367 = v351;
                let v368 = f32(v367);
                let v369 = f32(v41);
                let v370 = v368 - v369;
                let v371 = bitcast<f32>(0u);
                var v372 = v371;
                if (v70) {
                    let v374 = v341[0];
                    let v375 = v374 + v370;
                    v372 = v375;
                } else {
                    let v378 = v341[0];
                    v372 = v378;
                }
                let v381 = v372;
                let v382 = bitcast<f32>(0u);
                var v383 = v382;
                if (v70) {
                    let v385 = v341[1];
                    v383 = v385;
                } else {
                    let v388 = v341[1];
                    let v389 = v388 + v370;
                    v383 = v389;
                }
                let v392 = v383;
                let v393 = v340[0];
                let v394 = v381 / v393;
                let v395 = v340[1];
                let v396 = v392 / v395;
                let v397 = vec2<f32>(v394, v396);
                let v398 = bitcast<f32>(0u);
                let v399 = textureSampleLevel(hRes0, hRes1, v397, v398);
                let v400 = v345;
                let v401 = v399[0];
                let v402 = v400 + v401;
                v345 = v402;
                let v404 = v347;
                let v405 = v399[1];
                let v406 = v404 + v405;
                v347 = v406;
                let v408 = v349;
                let v409 = v399[2];
                let v410 = v408 + v409;
                v349 = v410;
                let v412 = v351;
                let v413 = 1u;
                let v414 = v412 + v413;
                v351 = v414;
            }
            let v417 = v351;
            let v418 = f32(v417);
            let v419 = v345;
            let v420 = v419 / v418;
            let v421 = v420 * v342;
            let v422 = v347;
            let v423 = v422 / v418;
            let v424 = v423 * v342;
            let v425 = v349;
            let v426 = v425 / v418;
            let v427 = v426 * v342;
            let v428 = vec4<f32>(v421, v424, v427, v342);
            v49 = v428;
        }
    }
    let v432 = v49;
    dst.a433 = v432;
    return dst;
}
