/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLVideoSurface.h"
#import "TGLVideoPlayer.h"
#import "TGLSoftVideo.h"
#import <AVFoundation/AVFoundation.h>
#import <QuartzCore/QuartzCore.h>
#import <OpenGLES/EAGL.h>
#import <OpenGLES/EAGLDrawable.h>
#import <OpenGLES/ES2/gl.h>
#import <OpenGLES/ES2/glext.h>

/* ---- the CPU decoder's pictures: three planes to RGB in a shader, which also cuts the circle out (cheaper than a layer mask) */
@interface TGLSoftPicture : UIView <TGLSoftVideoView>
@end

static const char *const kVertex =
    "attribute vec2 pos; attribute vec2 tc; varying vec2 v;\n"
    "void main() { v = tc; gl_Position = vec4(pos, 0.0, 1.0); }\n";
static const char *const kFragment =
    "precision mediump float; varying vec2 v;\n"
    "uniform sampler2D ty, tu, tv; uniform vec3 wy; uniform mat3 m; uniform vec2 cs, us; uniform vec3 circle;\n"
    "void main() {\n"
    "  float y = (texture2D(ty, vec2(v.x * cs.x, v.y)).r - wy.x) * wy.y;\n"
    "  float u = texture2D(tu, vec2(v.x * us.x, v.y)).r - 0.5;\n"
    "  float w = texture2D(tv, vec2(v.x * us.y, v.y)).r - 0.5;\n"
    "  vec3 c = clamp(m * vec3(y, u, w), 0.0, 1.0);\n"
    "  float a = circle.z > 0.0 ? clamp(circle.z - distance(gl_FragCoord.xy, circle.xy) + 0.5, 0.0, 1.0) : 1.0;\n"
    "  gl_FragColor = vec4(c * a, a);\n"
    "}\n";

@implementation TGLSoftPicture {
    EAGLContext *_context;
    GLuint _framebuffer, _renderbuffer, _program, _textures[3];
    GLint _width, _height;
    CGSize _sized;
@public
    BOOL _fill, _round;
}

+ (Class)layerClass { return [CAEAGLLayer class]; }

- (void)dealloc { [self teardown]; }

- (void)teardown
{
    EAGLContext *old = [EAGLContext currentContext];
    if (!_context) return;
    [EAGLContext setCurrentContext:_context];
    if ([UIApplication sharedApplication].applicationState != UIApplicationStateBackground) glFinish();
    glDeleteTextures(3, _textures);
    glDeleteProgram(_program);
    glDeleteFramebuffers(1, &_framebuffer);
    glDeleteRenderbuffers(1, &_renderbuffer);
    [EAGLContext setCurrentContext:old == _context ? nil : old];
    _context = nil;
}

static GLuint TGLShader(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    return s;
}

- (BOOL)setUp
{
    CAEAGLLayer *layer = (CAEAGLLayer *)self.layer;
    GLuint vs, fs;
    GLint linked = 0;
    int i;
    if (_context) return YES;
    layer.opaque = !_round;
    layer.contentsScale = [UIScreen mainScreen].scale;
    layer.drawableProperties = [NSDictionary dictionaryWithObjectsAndKeys:[NSNumber numberWithBool:NO], kEAGLDrawablePropertyRetainedBacking,
                                kEAGLColorFormatRGBA8, kEAGLDrawablePropertyColorFormat, nil];
    _context = [[EAGLContext alloc] initWithAPI:kEAGLRenderingAPIOpenGLES2];
    if (!_context || ![EAGLContext setCurrentContext:_context]) { _context = nil; return NO; }
    glGenFramebuffers(1, &_framebuffer);
    glGenRenderbuffers(1, &_renderbuffer);
    vs = TGLShader(GL_VERTEX_SHADER, kVertex);
    fs = TGLShader(GL_FRAGMENT_SHADER, kFragment);
    _program = glCreateProgram();
    glAttachShader(_program, vs);
    glAttachShader(_program, fs);
    glBindAttribLocation(_program, 0, "pos");
    glBindAttribLocation(_program, 1, "tc");
    glLinkProgram(_program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    glGetProgramiv(_program, GL_LINK_STATUS, &linked);
    glGenTextures(3, _textures);
    for (i = 0; i < 3; i++) {
        glBindTexture(GL_TEXTURE_2D, _textures[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    return linked != 0;
}

- (void)showFrame:(const tgl_swframe *)f rotation:(int)rotation
{
    /* texture corners of the picture for the screen corners bottom left, bottom right, top left, top right, per quarter turn */
    static const GLfloat corners[4][8] = {
        { 0, 1, 1, 1, 0, 0, 1, 0 }, { 1, 1, 1, 0, 0, 1, 0, 0 }, { 1, 0, 0, 0, 1, 1, 0, 1 }, { 0, 0, 0, 1, 1, 0, 1, 1 }
    };
    static const GLfloat video601[9] = { 1, 1, 1, 0, -0.392f, 2.017f, 1.596f, -0.813f, 0 };
    static const GLfloat video709[9] = { 1, 1, 1, 0, -0.213f, 2.112f, 1.793f, -0.533f, 0 };
    static const GLfloat full601[9] = { 1, 1, 1, 0, -0.344f, 1.772f, 1.402f, -0.714f, 0 };
    GLfloat pos[8], x, y;
    CGSize size = self.bounds.size;
    float pw, ph, scale;
    int i, turn = (rotation / 90) & 3, cw, ch;
    if (!f->plane[0] || size.width < 1 || size.height < 1 || f->stride[0] > 2048 || f->height > 2048) return;
    if (![self setUp] || ![EAGLContext setCurrentContext:_context]) return;
    glBindFramebuffer(GL_FRAMEBUFFER, _framebuffer);
    glBindRenderbuffer(GL_RENDERBUFFER, _renderbuffer);
    if (!CGSizeEqualToSize(size, _sized)) {
        if (![_context renderbufferStorage:GL_RENDERBUFFER fromDrawable:(CAEAGLLayer *)self.layer]) return;
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, _renderbuffer);
        glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_WIDTH, &_width);
        glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_HEIGHT, &_height);
        _sized = size;
    }
    cw = (f->width + 1) / 2;
    ch = (f->height + 1) / 2;
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (i = 0; i < 3; i++) {                  /* ES 2 has no row length: upload whole rows, sample only the picture's part */
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, _textures[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, f->stride[i], i ? ch : f->height, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, f->plane[i]);
    }
    pw = (float)f->width * f->sar_num / f->sar_den;
    ph = f->height;
    if (turn & 1) { float t = pw; pw = ph; ph = t; }
    scale = _fill ? MAX(_width / pw, _height / ph) : MIN(_width / pw, _height / ph);
    x = pw * scale / _width;
    y = ph * scale / _height;
    pos[0] = -x; pos[1] = -y; pos[2] = x; pos[3] = -y; pos[4] = -x; pos[5] = y; pos[6] = x; pos[7] = y;
    glViewport(0, 0, _width, _height);
    glClearColor(0, 0, 0, _round ? 0 : 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(_program);
    glUniform1i(glGetUniformLocation(_program, "ty"), 0);
    glUniform1i(glGetUniformLocation(_program, "tu"), 1);
    glUniform1i(glGetUniformLocation(_program, "tv"), 2);
    glUniform3f(glGetUniformLocation(_program, "wy"), f->full_range ? 0 : 16.0f / 255, f->full_range ? 1 : 1.164f, 0);
    glUniformMatrix3fv(glGetUniformLocation(_program, "m"), 1, GL_FALSE, f->full_range ? full601 : f->bt709 ? video709 : video601);
    /* half a texel short of the edge, so that the padding beside the picture never bleeds in */
    glUniform2f(glGetUniformLocation(_program, "cs"), (f->width - 0.5f) / f->stride[0], 0);
    glUniform2f(glGetUniformLocation(_program, "us"), (cw - 0.5f) / f->stride[1], (cw - 0.5f) / f->stride[2]);
    glUniform3f(glGetUniformLocation(_program, "circle"), _width / 2.0f, _height / 2.0f, _round ? MIN(_width, _height) / 2.0f : 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, pos);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, corners[turn]);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    [_context presentRenderbuffer:GL_RENDERBUFFER];
}
@end

/* ---- the surface --------------------------------------------------------------------------------------- */

@implementation TGLVideoSurface {
    AVPlayerLayer *_layer;
    TGLSoftPicture *_picture;
    __weak TGLSoftVideo *_video;
    BOOL _fill, _round;
}

- (id)initWithFrame:(CGRect)frame fill:(BOOL)fill round:(BOOL)round
{
    self = [super initWithFrame:frame];
    if (self) {
        _fill = fill;
        _round = round;
        self.userInteractionEnabled = NO;
        self.backgroundColor = [UIColor clearColor];
    }
    return self;
}

- (void)update
{
    TGLVideoPlayer *p = [TGLVideoPlayer sharedPlayer];
    TGLSoftVideo *soft = p.softVideo;
    if (soft != _video || (!soft && _picture)) {
        [_picture removeFromSuperview];
        _picture = nil;
        _video = soft;
        if (soft) {
            _picture = [[TGLSoftPicture alloc] initWithFrame:self.bounds];
            _picture->_fill = _fill;
            _picture->_round = _round;
            _picture.userInteractionEnabled = NO;
            [self addSubview:_picture];
            [soft addView:_picture];
        }
    }
    if (p.player && !_layer) {
        _layer = [AVPlayerLayer playerLayerWithPlayer:p.player];
        _layer.videoGravity = _fill ? AVLayerVideoGravityResizeAspectFill : AVLayerVideoGravityResizeAspect;
        _layer.frame = self.bounds;
        if (_round) {
            _layer.cornerRadius = self.bounds.size.width / 2;   /* a source larger than the circle is cropped to it on every system */
            _layer.masksToBounds = YES;
        }
        [self.layer addSublayer:_layer];
        [p watchLayer:_layer];
    } else if (!p.player && _layer) {
        [_layer removeFromSuperlayer];
        _layer = nil;
    } else if (_layer && _layer.player != p.player) {
        _layer.player = p.player;
    }
}

- (void)layoutSubviews
{
    [super layoutSubviews];
    _layer.frame = self.bounds;
    if (_picture && !CGRectEqualToRect(_picture.frame, self.bounds)) {
        _picture.frame = self.bounds;
        [_video addView:_picture];               /* draws the current picture again: a paused video has no next one */
    }
}
@end
