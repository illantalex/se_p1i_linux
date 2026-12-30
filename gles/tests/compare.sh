#!/bin/sh
# compare.sh DIR: the scenes in float and in integers, on the software renderer and the simulated core
d=$1; export ASAN_OPTIONS=detect_leaks=0
P1I_GLES_TNL=0 $d/scenes $d/sw_float.bin & P1I_GLES_TNL=1 $d/scenes $d/sw_int.bin &
P1I_HOST_MBX=1 P1I_GLES_TNL=0 $d/scenes $d/mbx_float.bin & P1I_HOST_MBX=1 $d/scenes $d/mbx_int.bin & wait
r=0
# The software renderer has no mipmaps and a finer depth offset; the core has no masks for single colours
export KNOWN="offset offset_scale mip_nearest mip_linear mip_trilinear masks"
for k in sw_int mbx_float mbx_int; do
	echo "-- software renderer, float, and $k"
	python3 "$(dirname "$0")/compare.py" $d/sw_float.bin $d/$k.bin $2 || r=1
done
exit $r
