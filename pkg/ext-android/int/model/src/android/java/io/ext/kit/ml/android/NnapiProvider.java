package io.ext.kit.ml.android;

import io.ext.kit.ml.MlException;
import io.ext.kit.ml.MlInstalledModel;
import io.ext.kit.ml.MlProvider;
import io.ext.kit.ml.MlSession;
import io.ext.kit.ml.MlTensor;

import java.util.List;

/** NNAPI-backed model provider stub. */
public final class NnapiProvider implements MlProvider {
    @Override
    public String name() { return "nnapi"; }

    @Override
    public List<String> capabilities() {
        return java.util.List.of();
    }

    @Override
    public MlSession load(MlInstalledModel model) throws MlException {
        throw new MlException(MlException.Kind.UNAVAILABLE,
                "NNAPI model loading is not implemented in this stub");
    }

    private static final class NnapiSession implements MlSession {
        @Override
        public List<MlTensor> infer(List<MlTensor> inputs) throws MlException {
            throw new MlException(MlException.Kind.UNAVAILABLE, "NNAPI inference is not implemented");
        }

        @Override
        public void close() throws MlException {}
    }
}
