# DeepFist model (bundled)

`deepfist.onnx` and `deepfist.onnx.json` from the n9bc/DeepFist release
exp27_bt-champion; LICENSE (GPL-3.0-or-later) from commit
930bd3cea7d9bf19fd45413acc9064b54c722871. Sizes and SHA-256 as pinned in
src/core/CwModelAssets.cpp.

The build copies them next to the executable as `models/deepfist/`; the
DeepFist backend uses that folder (size and SHA-256 still checked) instead of
downloading.
