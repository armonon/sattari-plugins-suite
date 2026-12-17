# cmake -DDIR=<bundle Resources> -DFILES=a.onnx,b.onnx -P RemoveModels.cmake
# Models this build leaves out, in case an earlier build in the same folder copied them.
string(REPLACE "," ";" _files "${FILES}")
foreach(_f IN LISTS _files)
    file(REMOVE "${DIR}/${_f}")
endforeach()
