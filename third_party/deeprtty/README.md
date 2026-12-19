# DeepRTTY model (bundled)

`model.onnx` and `model.onnx.json` from e04/DeepRTTY, commit
9cc243b730f96ac1804386e21b8fc96b869c4df9 (MIT, see LICENSE).

- model.onnx: 14035612 bytes, SHA-256
  84b80f2cdea5b8bc21564ab2aa42839ee81d25b614a98309d9bef0ef1230bfa7

The build copies the model next to the executable as
`models/deeprtty/model.onnx`; the RTTY decoder loads it from there and never
downloads anything. A release must ship that folder.
