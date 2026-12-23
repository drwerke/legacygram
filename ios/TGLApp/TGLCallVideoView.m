/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLCallVideoView.h"
#import "TGLClient.h"
#import <OpenGLES/ES2/gl.h>
#import <OpenGLES/ES2/glext.h>
#import <CoreVideo/CoreVideo.h>
#import <QuartzCore/QuartzCore.h>
#include "tgl_video.h"

static const char *const kVertex =
    "attribute vec2 pos; attribute vec2 tex; varying vec2 t; void main() { gl_Position = vec4(pos, 0.0, 1.0); t = tex; }";
/* BT.601, video range: what VP8 and the phone's H.264 carry. With nv12 the two chroma samples come together, U in r and V in a. */
static const char *const kFragment =
    "precision mediump float; varying vec2 t; uniform sampler2D sy; uniform sampler2D su; uniform sampler2D sv; uniform float nv12;"
    "void main() { float y = 1.164 * (texture2D(sy, t).r - 0.0625); float u = texture2D(su, t).r - 0.5; float v = mix(texture2D(sv, t).r, texture2D(su, t).a, nv12) - 0.5;"
    " gl_FragColor = vec4(y + 1.596 * v, y - 0.391 * u - 0.813 * v, y + 2.018 * u, 1.0); }";

@implementation TGLCallVideoView {
    EAGLContext *_context;
    CADisplayLink *_link;
    GLuint _framebuffer, _renderbuffer, _program, _textures[3];
    GLint _width, _height;
    unsigned _serial;
    int _picW, _picH, _turn;
    /* a hardware decoded picture is drawn from its own memory */
    CVOpenGLESTextureCacheRef _cache;
    CVPixelBufferRef _buffer;
    CVOpenGLESTextureRef _luma, _chroma;
    GLint _nv12;
    BOOL _drawing, _hasPicture;
}

+ (Class)layerClass { return [CAEAGLLayer class]; }

- (id)initWithFrame:(CGRect)frame
{
    self = [super initWithFrame:frame];
    if (self) {
        CAEAGLLayer *l = (CAEAGLLayer *)self.layer;
        l.opaque = YES;
        self.contentScaleFactor = 1;                 /* a small picture needs no retina buffer */
        self.backgroundColor = [UIColor blackColor];
        _context = [[EAGLContext alloc] initWithAPI:kEAGLRenderingAPIOpenGLES2];
        if (_context && [EAGLContext setCurrentContext:_context]) [self setUp];
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(enteredBackground)
                                                     name:UIApplicationDidEnterBackgroundNotification object:nil];
    }
    return self;
}

static GLuint compile(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    return s;
}

- (void)setUp
{
    GLuint vs = compile(GL_VERTEX_SHADER, kVertex), fs = compile(GL_FRAGMENT_SHADER, kFragment);
    int i;
    _program = glCreateProgram();
    glAttachShader(_program, vs);
    glAttachShader(_program, fs);
    glBindAttribLocation(_program, 0, "pos");
    glBindAttribLocation(_program, 1, "tex");
    glLinkProgram(_program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    glUseProgram(_program);
    glUniform1i(glGetUniformLocation(_program, "sy"), 0);
    glUniform1i(glGetUniformLocation(_program, "su"), 1);
    glUniform1i(glGetUniformLocation(_program, "sv"), 2);
    glGenTextures(3, _textures);
    for (i = 0; i < 3; i++) {
        glBindTexture(GL_TEXTURE_2D, _textures[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);     /* required for non-power-of-two sizes */
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    _nv12 = glGetUniformLocation(_program, "nv12");
    glGenFramebuffers(1, &_framebuffer);
    glGenRenderbuffers(1, &_renderbuffer);
}

- (void)layoutSubviews
{
    [super layoutSubviews];
    if (!_context || [UIApplication sharedApplication].applicationState != UIApplicationStateActive) return;
    [EAGLContext setCurrentContext:_context];
    glBindFramebuffer(GL_FRAMEBUFFER, _framebuffer);
    glBindRenderbuffer(GL_RENDERBUFFER, _renderbuffer);
    [_context renderbufferStorage:GL_RENDERBUFFER fromDrawable:(CAEAGLLayer *)self.layer];
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, _renderbuffer);
    glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_WIDTH, &_width);
    glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_HEIGHT, &_height);
    [self render];
}

- (BOOL)drawing { return _drawing; }

/* The display link retains its target: it exists only while we draw. */
- (void)setDrawing:(BOOL)on
{
    _drawing = on;
    if (on && !_link && _context) {
        _link = [CADisplayLink displayLinkWithTarget:self selector:@selector(tick)];
        _link.frameInterval = 3;                      /* 20 times a second is more than any picture arrives */
        [_link addToRunLoop:[NSRunLoop mainRunLoop] forMode:NSRunLoopCommonModes];
    } else if (!on && _link) {
        [_link invalidate];
        _link = nil;
    }
}

- (void)tick
{
    __block BOOL fresh = NO;
    if ([UIApplication sharedApplication].applicationState != UIApplicationStateActive) return;
    [EAGLContext setCurrentContext:_context];
    [[TGLClient sharedClient] withCallVideo:^(void *v) {
        tgl_video_frame f;
        if (!tgl_video_frame_get((tgl_video *)v, &_serial, &f)) return;
        if (f.picture) {                                      /* keep the buffer, give the frame back at once */
            fresh = [self adopt:&f];
            tgl_video_frame_release((tgl_video *)v, &f);
        } else {
            [self upload:&f];
            fresh = YES;
        }
    }];
    if (fresh) [self render];
}

/* The planes of an NV12 buffer as textures, without a copy. */
- (BOOL)adopt:(const tgl_video_frame *)f
{
    CVPixelBufferRef b = (CVPixelBufferRef)f->picture;
    CVOpenGLESTextureRef luma = NULL, chroma = NULL;
    int i;
    if (!_cache && CVOpenGLESTextureCacheCreate(NULL, NULL, _context, NULL, &_cache) != kCVReturnSuccess) return NO;
    [self dropPicture];
    CVOpenGLESTextureCacheFlush(_cache, 0);
    glActiveTexture(GL_TEXTURE0);
    if (CVOpenGLESTextureCacheCreateTextureFromImage(NULL, _cache, b, NULL, GL_TEXTURE_2D, GL_LUMINANCE, f->w, f->h,
                                                     GL_LUMINANCE, GL_UNSIGNED_BYTE, 0, &luma) != kCVReturnSuccess) return NO;
    glActiveTexture(GL_TEXTURE1);
    if (CVOpenGLESTextureCacheCreateTextureFromImage(NULL, _cache, b, NULL, GL_TEXTURE_2D, GL_LUMINANCE_ALPHA, f->w / 2, f->h / 2,
                                                     GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, 1, &chroma) != kCVReturnSuccess) {
        CFRelease(luma);
        return NO;
    }
    _buffer = CVPixelBufferRetain(b);
    _luma = luma; _chroma = chroma;
    for (i = 0; i < 2; i++) {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, CVOpenGLESTextureGetName(i ? chroma : luma));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    _picW = f->w; _picH = f->h; _turn = f->rotation;
    _hasPicture = YES;
    return YES;
}

- (void)dropPicture
{
    if (_luma) CFRelease(_luma);
    if (_chroma) CFRelease(_chroma);
    if (_buffer) CVPixelBufferRelease(_buffer);
    _luma = _chroma = NULL;
    _buffer = NULL;
}

/* The last moment GL may still be used: textures of the decoder's buffers go now, and the next picture makes new ones. */
- (void)enteredBackground
{
    if (!_context || !_buffer) return;
    [EAGLContext setCurrentContext:_context];
    [self dropPicture];
    CVOpenGLESTextureCacheFlush(_cache, 0);
    _hasPicture = NO;
    glFinish();
}

- (void)upload:(const tgl_video_frame *)f
{
    const uint8_t *planes[3] = { f->y, f->u, f->v };
    int i;
    if (_buffer) [self dropPicture];
    for (i = 0; i < 3; i++) {
        int w = i ? (f->w + 1) / 2 : f->w, h = i ? (f->h + 1) / 2 : f->h;
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, _textures[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, w, h, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, planes[i]);
    }
    _picW = f->w; _picH = f->h; _turn = f->rotation;
    _hasPicture = YES;
}

- (void)render
{
    /* corners: bottom left, bottom right, top left, top right; texture coordinates of an upright picture */
    static const GLfloat upright[4][2] = { { 0, 1 }, { 1, 1 }, { 0, 0 }, { 1, 0 } };
    static const int turned[4][4] = { { 0, 1, 2, 3 }, { 1, 3, 0, 2 }, { 3, 2, 1, 0 }, { 2, 0, 3, 1 } };   /* 0, 90, 180, 270 clockwise */
    GLfloat pos[8], tex[8], sx = 1, sy = 1;
    float pw, ph;
    int i, k;
    if (!_width || !_height) return;
    glBindFramebuffer(GL_FRAMEBUFFER, _framebuffer);
    glViewport(0, 0, _width, _height);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (_hasPicture) {
        pw = _turn % 180 ? (float)_picH : (float)_picW; ph = _turn % 180 ? (float)_picW : (float)_picH;
        {
            float view = (float)_width / (float)_height, pic = pw / ph;
            /* fill the screen when the shapes are close, else show the whole picture */
            BOOL fill = pic / view < 1.35f && view / pic < 1.35f;
            if ((pic > view) != fill) sy = view / pic; else sx = pic / view;
        }
        k = (_turn / 90) & 3;
        for (i = 0; i < 4; i++) {
            pos[2 * i] = (i & 1 ? 1 : -1) * sx;
            pos[2 * i + 1] = (i & 2 ? 1 : -1) * sy;
            /* turning the picture clockwise = each screen corner takes the texture of the corner before it */
            tex[2 * i] = upright[turned[k][i]][0];
            tex[2 * i + 1] = upright[turned[k][i]][1];
        }
        glUseProgram(_program);
        for (i = 0; i < 3; i++) {                     /* which textures hold the picture depends on who decoded it */
            glActiveTexture(GL_TEXTURE0 + i);
            glBindTexture(GL_TEXTURE_2D, !_buffer ? _textures[i] : CVOpenGLESTextureGetName(i ? _chroma : _luma));
        }
        glUniform1f(_nv12, _buffer ? 1 : 0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, pos);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, tex);
        glEnableVertexAttribArray(1);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    glBindRenderbuffer(GL_RENDERBUFFER, _renderbuffer);
    [_context presentRenderbuffer:GL_RENDERBUFFER];
}

- (void)dealloc
{
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    if (!_context) return;
    /* A call that ends while the app is in the background must not issue GL commands (iOS kills the app for it): the objects
     * then go with the context. */
    if ([UIApplication sharedApplication].applicationState == UIApplicationStateActive && [EAGLContext setCurrentContext:_context]) {
        glDeleteTextures(3, _textures);
        glDeleteFramebuffers(1, &_framebuffer);
        glDeleteRenderbuffers(1, &_renderbuffer);
        glDeleteProgram(_program);
    }
    [self dropPicture];                               /* none is left if the app is in the background */
    if (_cache) CFRelease(_cache);
    if ([EAGLContext currentContext] == _context) [EAGLContext setCurrentContext:nil];
}

@end
