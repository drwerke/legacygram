/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See TGLReactnText.h. */
#import "TGLReactnText.h"
#import "TGLEmojiText.h"

/* The emoji as the system font of iOS 6 shows it, nil when it would be a box: banner and lock screen use that font only. */
static NSString *TGLSystemEmoji(NSString *emoji)
{
    NSString *d = [emoji length] ? [TGLEmojiText displayTextForText:emoji] : nil;
    if (![d length] || [d rangeOfString:@"\uFFFC"].location != NSNotFound) return nil;
    return [d isEqualToString:@"\u2764"] ? @"\u2764\uFE0F" : d;       /* the bare heart would be drawn as a black sign */
}

void TGLReactionStrings(TGLNotifyEvent *e, BOOL preview, NSString *messageLabel, NSString **title, NSString **text, NSString **body)
{
    NSString *who = [e.sender length] ? e.sender : NSLocalizedString(@"reactn.someone", nil);
    NSString *emoji = TGLSystemEmoji(e.emoji), *line;
    BOOL quoted = e.known && [messageLabel length];
    if (!preview) {
        *title = NSLocalizedString(@"app.name", nil);
        *text = NSLocalizedString(@"reactn.generic", nil);
        *body = *text;
        return;
    }
    if (emoji)
        line = quoted ? [NSString stringWithFormat:NSLocalizedString(@"reactn.emoji.quoted", nil), who, emoji, messageLabel]
                      : [NSString stringWithFormat:NSLocalizedString(@"reactn.emoji.plain", nil), who, emoji];
    else
        line = quoted ? [NSString stringWithFormat:NSLocalizedString(@"reactn.word.quoted", nil), who, messageLabel]
                      : [NSString stringWithFormat:NSLocalizedString(@"reactn.word.plain", nil), who];
    *title = [e.title length] ? e.title : NSLocalizedString(@"app.name", nil);
    *text = line;
    *body = e.group && [e.title length] ? [NSString stringWithFormat:NSLocalizedString(@"notify.chat", nil), e.title, line] : line;
}
