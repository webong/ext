# Linux ML

Linux can use the optional ONNX Runtime CPU provider in
[`xallet.app/tab/onnxruntime`](https://github.com/xallet/tab/tree/main/onnxruntime). That adapter owns
the Linux and Windows `ext.intelligence.tensor/v1` guests and their standalone builds.

The Go default provider reports `ErrUnavailable`; applications select an
installed, trusted provider explicitly. Portable model contracts remain in
`src/ctn/contract/model`.
