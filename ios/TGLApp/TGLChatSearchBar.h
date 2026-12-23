/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLChatSearchBar: the strip of a search inside one chat: the field, the place among the results and the two arrows. The
 * conversation is its search bar's delegate. Main thread only. */
#import <UIKit/UIKit.h>

#define TGL_CHAT_SEARCH_HEIGHT 72

@interface TGLChatSearchBar : UIView
@property (nonatomic, readonly) UISearchBar *searchBar;
@property (nonatomic, readonly) UIButton *olderButton, *newerButton;
- (void)setStatus:(NSString *)status;
@end
