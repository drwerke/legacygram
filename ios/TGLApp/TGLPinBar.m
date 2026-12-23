/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLPinBar.h"
#import "TGLTheme.h"

@implementation TGLPinBar {
    UIView *_line, *_edge;
    UILabel *_title, *_text;
    UIButton *_close;
}
@synthesize closeButton = _close;

- (id)initWithFrame:(CGRect)frame
{
    self = [super initWithFrame:frame];
    if (self) {
        self.backgroundColor = [UIColor colorWithWhite:0.97 alpha:1];
        _line = [[UIView alloc] init];
        _line.backgroundColor = [TGLTheme accentColor];
        _edge = [[UIView alloc] init];
        _edge.backgroundColor = [UIColor colorWithWhite:0.72 alpha:1];
        _title = [[UILabel alloc] init];
        _title.font = [UIFont boldSystemFontOfSize:13];
        _title.textColor = [TGLTheme accentColor];
        _text = [[UILabel alloc] init];
        _text.font = [UIFont systemFontOfSize:14];
        _text.textColor = [TGLTheme primaryTextColor];
        _title.backgroundColor = _text.backgroundColor = [UIColor clearColor];
        _line.userInteractionEnabled = _edge.userInteractionEnabled = NO;
        _close = [UIButton buttonWithType:UIButtonTypeCustom];
        [_close setTitle:@"\u00d7" forState:UIControlStateNormal];
        [_close setTitleColor:[UIColor colorWithWhite:0.5 alpha:1] forState:UIControlStateNormal];
        _close.titleLabel.font = [UIFont systemFontOfSize:24];
        _close.accessibilityLabel = NSLocalizedString(@"pin.hide", nil);
        [self addSubview:_line];
        [self addSubview:_title];
        [self addSubview:_text];
        [self addSubview:_edge];
        [self addSubview:_close];
    }
    return self;
}

- (void)setText:(NSString *)text index:(NSUInteger)index count:(NSUInteger)count
{
    NSString *title = NSLocalizedString(@"pin.title", nil);
    if (count > 1) title = [title stringByAppendingFormat:@" %lu/%lu", (unsigned long)(count - index), (unsigned long)count];
    _title.text = title;
    _text.text = [text stringByReplacingOccurrencesOfString:@"\n" withString:@" "];
    self.accessibilityLabel = [NSString stringWithFormat:@"%@. %@", title, _text.text];
}

- (void)layoutSubviews
{
    CGRect b = self.bounds;
    [super layoutSubviews];
    _line.frame = CGRectMake(8, 6, 2, b.size.height - 12);
    _title.frame = CGRectMake(18, 5, b.size.width - 62, 17);
    _text.frame = CGRectMake(18, 22, b.size.width - 62, 18);
    _close.frame = CGRectMake(b.size.width - 44, 0, 44, b.size.height);
    _edge.frame = CGRectMake(0, b.size.height - 1, b.size.width, 1);
}

@end
