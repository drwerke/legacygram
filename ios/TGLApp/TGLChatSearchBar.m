/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLChatSearchBar.h"
#import "TGLTheme.h"

@implementation TGLChatSearchBar {
    UISearchBar *_searchBar;
    UIButton *_older, *_newer;
    UILabel *_status;
}
@synthesize searchBar = _searchBar, olderButton = _older, newerButton = _newer;

- (UIButton *)arrow:(NSString *)title label:(NSString *)label
{
    UIButton *b = [UIButton buttonWithType:UIButtonTypeCustom];
    [b setTitle:title forState:UIControlStateNormal];
    [b setTitleColor:[TGLTheme accentColor] forState:UIControlStateNormal];
    [b setTitleColor:[UIColor colorWithWhite:0.7 alpha:1] forState:UIControlStateDisabled];
    b.titleLabel.font = [UIFont boldSystemFontOfSize:18];
    b.accessibilityLabel = label;
    [self addSubview:b];
    return b;
}

- (id)initWithFrame:(CGRect)frame
{
    self = [super initWithFrame:frame];
    if (self) {
        self.backgroundColor = [UIColor colorWithWhite:0.97 alpha:1];
        _searchBar = [[UISearchBar alloc] init];
        _searchBar.placeholder = NSLocalizedString(@"search.in_chat", nil);
        _searchBar.tintColor = [UIColor colorWithRed:0.31 green:0.46 blue:0.63 alpha:1];
        _searchBar.autocorrectionType = UITextAutocorrectionTypeNo;
        _searchBar.showsCancelButton = YES;
        [self addSubview:_searchBar];
        _status = [[UILabel alloc] init];
        _status.font = [UIFont systemFontOfSize:13];
        _status.textColor = [UIColor colorWithWhite:0.4 alpha:1];
        _status.backgroundColor = [UIColor clearColor];
        [self addSubview:_status];
        _older = [self arrow:@"\u25b2" label:NSLocalizedString(@"search.older", nil)];
        _newer = [self arrow:@"\u25bc" label:NSLocalizedString(@"search.newer", nil)];
    }
    return self;
}

- (void)setStatus:(NSString *)status { _status.text = status; }

- (void)layoutSubviews
{
    CGFloat w = self.bounds.size.width;
    [super layoutSubviews];
    _searchBar.frame = CGRectMake(0, 0, w, 44);
    _status.frame = CGRectMake(10, 44, w - 130, 28);
    _older.frame = CGRectMake(w - 112, 44, 52, 28);
    _newer.frame = CGRectMake(w - 56, 44, 52, 28);
}

@end
