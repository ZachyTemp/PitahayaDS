#include <jni.h>
#include <EGL/egl.h>
#include <renderer/FrameQueue.h>

extern "C"
{

JNIEXPORT jlong JNICALL
Java_me_magnum_melonds_ui_emulator_render_GlContext_createContext(JNIEnv* env, jobject thiz, jlong display, jlong config, jlong sharedGlContext)
{
    auto eglDisplay = reinterpret_cast<EGLDisplay>(display);
    auto eglConfig = reinterpret_cast<EGLConfig>(config);
    auto eglSharedContext = reinterpret_cast<EGLContext>(sharedGlContext);

    int contextAttributes[] = {
        EGL_CONTEXT_CLIENT_VERSION, 3,
        EGL_NONE
    };
    return (jlong) eglCreateContext(eglDisplay, eglConfig, eglSharedContext, contextAttributes);
}

JNIEXPORT jboolean JNICALL
Java_me_magnum_melonds_ui_emulator_render_GlContext_makeCurrent(JNIEnv* env, jobject thiz, jlong display, jlong surface, jlong context)
{
    auto eglDisplay = reinterpret_cast<EGLDisplay>(display);
    auto eglSurface = reinterpret_cast<EGLSurface>(surface);
    auto eglContext = reinterpret_cast<EGLContext>(context);

    return (jboolean) eglMakeCurrent(eglDisplay, eglSurface, eglSurface, eglContext);
}

JNIEXPORT void JNICALL
Java_me_magnum_melonds_ui_emulator_render_GlContext_destroyContext(JNIEnv* env, jobject thiz, jlong display, jlong context)
{
    auto eglDisplay = reinterpret_cast<EGLDisplay>(display);
    auto eglContext = reinterpret_cast<EGLContext>(context);

    eglDestroyContext(eglDisplay, eglContext);
}

JNIEXPORT jint JNICALL
Java_me_magnum_melonds_ui_emulator_render_GlContext_uploadStagedFrameNative(JNIEnv*, jobject, jint textureId, jlong pixels)
{
    GLuint texture = textureId;
    glActiveTexture(GL_TEXTURE0);
    if (!texture)
    {
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, SOFTWARE_FRAME_WIDTH, SOFTWARE_FRAME_HEIGHT);
    }
    else
    {
        glBindTexture(GL_TEXTURE_2D, texture);
    }
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, SOFTWARE_FRAME_WIDTH, SOFTWARE_FRAME_HEIGHT,
                    GL_RGBA, GL_UNSIGNED_BYTE, reinterpret_cast<const void*>(pixels));
    glBindTexture(GL_TEXTURE_2D, 0);
    return texture;
}

}
