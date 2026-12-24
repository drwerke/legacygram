/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See TGLBots.h. Everything a bot sends is untrusted: addresses are checked and shown before they are opened, nothing is
 * shared without being asked for, and no password ever leaves the device. */
#import "TGLBots.h"
#import "TGLClient.h"
#import "TGLConversationViewController.h"
#import "TGLErrorText.h"
#import "TGLForwardPickerViewController.h"
#import "TGLLinks.h"
#import "TGLProfileViewController.h"
#import "TGLRootViewController.h"
#import "TGLSplitViewController.h"
#import "TGLTheme.h"
#import <QuartzCore/QuartzCore.h>

#define kButtonH 36.0
#define kButtonGap 3.0
#define kKeyH 42.0
#define kKeyGap 6.0
#define kCommandH 40.0
enum { kAlertURL = 1, kAlertPhone };

static NSString *const TGLBotsBusyNotification = @"TGLBotsBusy";
static NSString *sBusy;                      /* "peer:message:row:column" of the callback being waited for */
static NSString *sPendingInput, *sPendingPeer; /* text for the chat picked by a switch button */

/* What the conversation screen already has and this part only uses. */
@interface TGLConversationViewController (TGLBotsInternal)
- (void)showHint:(NSString *)text;
- (void)alertText:(NSString *)text;
- (void)alertError:(NSError *)error;
- (void)relayoutBarAnimated;
- (void)closeStickers;
- (void)openProfileOfPeer:(TGLPeer *)peer;
- (void)textViewDidChange:(UITextView *)tv;
- (CGFloat)stickerPanelHeight;
@end

@implementation TGLBotResult
@end
@implementation TGLBotCommand
@end

static NSString *TGLBotString(const char *s)
{
    NSString *r = [NSString stringWithUTF8String:s];
    return r ? r : @"";
}

TGLBotResult *TGLBotsPerform(tgl_chats *s, tgl_peer p, NSInteger op, int msgID, int arg, int *rc)
{
    TGLBotResult *r = [[TGLBotResult alloc] init];
    if (op == TGLBotOpCallback) {
        tgl_bot_answer *a = (tgl_bot_answer *)malloc(sizeof *a);
        if (!a) { *rc = TGL_ERR_MEM; return nil; }
        *rc = tgl_chats_bot_callback(s, p, msgID, arg / 100, arg % 100, a);
        if (*rc == TGL_OK) {
            r.timeout = a->timeout != 0;
            r.alert = a->alert != 0;
            r.message = TGLBotString(a->message);
            r.url = TGLBotString(a->url);
        }
        free(a);
    } else if (op == TGLBotOpPhone) {
        *rc = tgl_chats_bot_share_phone(s, p, arg);
    } else if (op == TGLBotOpCommands) {
        tgl_bot_command *list = (tgl_bot_command *)calloc(TGL_BOT_CMDS_MAX, sizeof *list);
        int i, n;
        if (!list) { *rc = TGL_ERR_MEM; return nil; }
        *rc = tgl_chats_bot_commands_load(s, p);
        n = tgl_chats_bot_commands(s, p, list, TGL_BOT_CMDS_MAX);
        NSMutableArray *out = [NSMutableArray array];
        for (i = 0; i < n; i++) {
            TGLBotCommand *c = [[TGLBotCommand alloc] init];
            c.command = [TGLBotString(list[i].command) stringByAppendingString:TGLBotString(list[i].suffix)];
            c.details = TGLBotString(list[i].description);
            [out addObject:c];
        }
        r.commands = out;
        free(list);
    } else {
        *rc = TGL_ERR_ARG;
    }
    return r;
}

static const tgl_markup *TGLMarkup(NSData *d) { return d ? (const tgl_markup *)[d bytes] : NULL; }

NSArray *TGLBotButtonRects(NSData *markup, CGRect bubble, BOOL outgoing, BOOL bubbleless, CGFloat width)
{
    const tgl_markup *m = TGLMarkup(markup);
    NSMutableArray *rects;
    CGFloat tail = bubbleless ? 0 : 6, avail = MIN(floor(width * 0.82), 460) - tail, w, x, y;
    int r, c;
    if (tgl_markup_kind(m) != TGL_MK_INLINE || !tgl_markup_rows(m)) return nil;
    w = MAX(bubble.size.width - tail, MIN(avail, 260));
    x = outgoing ? CGRectGetMaxX(bubble) - (bubbleless ? 0 : tail) - w : CGRectGetMinX(bubble) + tail;
    x = MAX(4, MIN(x, width - w - 4));
    y = CGRectGetMaxY(bubble) + kButtonGap;
    rects = [NSMutableArray array];
    for (r = 0; r < tgl_markup_rows(m); r++) {
        int n = tgl_markup_row_count(m, r);
        CGFloat each = (w - (n - 1) * kButtonGap) / n;
        for (c = 0; c < n; c++) {
            CGFloat left = floor(x + c * (each + kButtonGap));
            CGFloat right = floor(x + c * (each + kButtonGap) + each);
            [rects addObject:[NSValue valueWithCGRect:CGRectMake(left, y, right - left, kButtonH)]];
        }
        y += kButtonH + kButtonGap;
    }
    return rects;
}

/* A rounded, lightly glossy button back, drawn once per colour and stretched. */
static UIImage *TGLBotBack(UIColor *color, CGFloat gloss)
{
    static NSMutableDictionary *cache;
    NSString *key = [NSString stringWithFormat:@"%@/%.2f", [color description], gloss];
    UIImage *img;
    if (!cache) cache = [NSMutableDictionary dictionary];
    if ((img = [cache objectForKey:key])) return img;
    UIGraphicsBeginImageContextWithOptions(CGSizeMake(13, kButtonH), NO, 0);
    UIBezierPath *path = [UIBezierPath bezierPathWithRoundedRect:CGRectMake(0, 0, 13, kButtonH) cornerRadius:6];
    [color setFill];
    [path fill];
    [[UIColor colorWithWhite:1 alpha:gloss] setFill];
    UIRectFillUsingBlendMode(CGRectMake(1, 1, 11, kButtonH / 2 - 1), kCGBlendModeSourceAtop);
    img = [UIGraphicsGetImageFromCurrentImageContext() resizableImageWithCapInsets:UIEdgeInsetsMake(0, 6, 0, 6)];
    UIGraphicsEndImageContext();
    [cache setObject:img forKey:key];
    return img;
}

static NSString *TGLBusyKey(TGLPeer *peer, int32_t msg, int row, int col)
{
    return [NSString stringWithFormat:@"%ld:%lld:%d:%d:%d", (long)peer.type, (long long)peer.peerID, msg, row, col];
}

/* The sign on a button that does something other than asking the bot. */
static NSString *TGLBotSign(int type)
{
    switch (type) {
    case TGL_BTN_URL: case TGL_BTN_URL_AUTH: return @" \u2197";
    case TGL_BTN_SWITCH: return @" \u21AA";
    case TGL_BTN_COPY: return @" \u2398";
    default: return @"";
    }
}

@implementation TGLBotButtonsView {
    TGLChatRow *_row;
    __weak id _target;
    NSMutableArray *_buttons;
    UIActivityIndicatorView *_spinner;
    UIView *_bubbleElement;                  /* VoiceOver: the message itself, next to its buttons */
}

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        self.backgroundColor = [UIColor clearColor];
        _buttons = [NSMutableArray array];
        _bubbleElement = [[UIView alloc] initWithFrame:CGRectZero];
        _bubbleElement.userInteractionEnabled = NO;
        _bubbleElement.isAccessibilityElement = YES;
        [self addSubview:_bubbleElement];
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(refreshBusy) name:TGLBotsBusyNotification object:nil];
    }
    return self;
}

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

- (BOOL)pointInside:(CGPoint)p withEvent:(UIEvent *)e
{
    for (UIButton *b in _buttons)
        if (!b.hidden && CGRectContainsPoint(b.frame, p)) return YES;
    return NO;
}

- (void)tapped:(UIButton *)b { [_target botButtonTappedInMessage:_row.message row:(int)b.tag / 100 column:(int)b.tag % 100]; }

- (void)configureForRow:(TGLChatRow *)row target:(id)target
{
    NSArray *rects = row.buttonRects;
    const tgl_markup *m = TGLMarkup(row.message.markup);
    NSUInteger i = 0;
    int r, c;
    _row = row;
    _target = target;
    _bubbleElement.frame = row.bubbleRect;
    _bubbleElement.accessibilityLabel = row.accessibilityText;
    for (r = 0; r < tgl_markup_rows(m); r++)
        for (c = 0; c < tgl_markup_row_count(m, r) && i < [rects count]; c++, i++) {
            tgl_button bt;
            UIButton *b;
            UIColor *color;
            if (!tgl_markup_button(m, r, c, &bt)) continue;
            if (i < [_buttons count]) b = [_buttons objectAtIndex:i];
            else {
                b = [UIButton buttonWithType:UIButtonTypeCustom];
                b.titleLabel.font = [UIFont boldSystemFontOfSize:13];
                b.titleLabel.lineBreakMode = NSLineBreakByTruncatingTail;
                b.titleLabel.shadowOffset = CGSizeMake(0, -1);
                b.titleEdgeInsets = UIEdgeInsetsMake(0, 5, 0, 5);
                [b setTitleShadowColor:[UIColor colorWithWhite:0 alpha:0.4] forState:UIControlStateNormal];
                [b setTitleColor:[UIColor whiteColor] forState:UIControlStateNormal];
                [b setTitleColor:[UIColor colorWithWhite:1 alpha:0.5] forState:UIControlStateDisabled];
                [b addTarget:self action:@selector(tapped:) forControlEvents:UIControlEventTouchUpInside];
                [self addSubview:b];
                [_buttons addObject:b];
            }
            color = bt.flags & TGL_BTNF_DANGER ? [UIColor colorWithRed:0.72 green:0.18 blue:0.16 alpha:0.85]
                  : bt.flags & TGL_BTNF_SUCCESS ? [UIColor colorWithRed:0.20 green:0.55 blue:0.22 alpha:0.85]
                  : bt.flags & TGL_BTNF_PRIMARY ? [UIColor colorWithRed:0.16 green:0.42 blue:0.80 alpha:0.85]
                  : [UIColor colorWithWhite:0.15 alpha:0.55];
            b.hidden = NO;
            b.tag = r * 100 + c;
            b.enabled = bt.type != TGL_BTN_DISABLED;
            b.frame = [[rects objectAtIndex:i] CGRectValue];
            [b setBackgroundImage:TGLBotBack(color, 0.12) forState:UIControlStateNormal];
            [b setBackgroundImage:TGLBotBack([UIColor colorWithWhite:0.1 alpha:0.8], 0) forState:UIControlStateHighlighted];
            [b setTitle:[TGLBotString(bt.text) stringByAppendingString:TGLBotSign(bt.type)] forState:UIControlStateNormal];
            b.accessibilityLabel = TGLBotString(bt.text);
        }
    for (; i < [_buttons count]; i++) [[_buttons objectAtIndex:i] setHidden:YES];
    [self refreshBusy];
}

- (void)refreshBusy
{
    UIButton *busy = nil;
    TGLPeer *p = [TGLChats sharedChats].openPeer;
    if (sBusy && p && _row.message.messageID > 0)
        for (UIButton *b in _buttons)
            if (!b.hidden && [sBusy isEqualToString:TGLBusyKey(p, _row.message.messageID, (int)b.tag / 100, (int)b.tag % 100)]) busy = b;
    if (!busy) {
        [_spinner removeFromSuperview];
        _spinner = nil;
        return;
    }
    if (!_spinner) _spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleWhite];
    _spinner.center = CGPointMake(CGRectGetMaxX(busy.frame) - 13, CGRectGetMidY(busy.frame));
    [self addSubview:_spinner];
    [_spinner startAnimating];
}
@end

/* What the keyboard glyphs look like: four keys for the bot's keyboard, a keyboard to go back. */
static UIImage *TGLBotGlyph(BOOL keyboard)
{
    CGContextRef c;
    UIImage *img;
    int i;
    UIGraphicsBeginImageContextWithOptions(CGSizeMake(22, 22), NO, 0);
    c = UIGraphicsGetCurrentContext();
    CGContextSetStrokeColorWithColor(c, [UIColor colorWithRed:0.42 green:0.48 blue:0.56 alpha:1].CGColor);
    CGContextSetFillColorWithColor(c, [UIColor colorWithRed:0.42 green:0.48 blue:0.56 alpha:1].CGColor);
    CGContextSetLineWidth(c, 1.5);
    if (keyboard) {
        CGContextStrokeRect(c, CGRectMake(1.5, 5, 19, 12.5));
        for (i = 0; i < 4; i++) {
            CGContextFillRect(c, CGRectMake(4 + i * 4, 7.5, 2, 2));
            CGContextFillRect(c, CGRectMake(4 + i * 4, 11, 2, 2));
        }
        CGContextFillRect(c, CGRectMake(6, 14.5, 10, 1.5));
    } else {
        for (i = 0; i < 4; i++)
            CGContextStrokeRect(c, CGRectMake(3 + (i % 2) * 9, 3 + (i / 2) * 9, 6.5, 6.5));
    }
    img = UIGraphicsGetImageFromCurrentImageContext();
    UIGraphicsEndImageContext();
    return img;
}

typedef struct { __unsafe_unretained NSArray *messages; } TGLScanContext;

static const tgl_markup *TGLScanMessage(void *ctx, size_t i, int *msgID, int *out)
{
    TGLMessage *m = [((TGLScanContext *)ctx)->messages objectAtIndex:i];
    *msgID = m.messageID;
    *out = m.outgoing;
    return TGLMarkup(m.markup);
}

@implementation TGLBotsController {
    __weak TGLConversationViewController *_owner;
    TGLPeer *_peer;
    __weak UIView *_view;
    __weak TGLInputBar *_bar;
    UIScrollView *_panel;
    UIButton *_start;
    UITableView *_commandTable;
    NSArray *_commands, *_shown;              /* all, and those that match what is typed */
    BOOL _commandsAsked, _panelOpen;
    int32_t _kbID, _seenKbID, _forceDone;
    NSData *_kb;
    CGFloat _panelWidth;
    UIAlertView *_alert;
    NSURL *_url;
    int32_t _phoneReply;
}

- (id)initWithOwner:(TGLConversationViewController *)owner peer:(TGLPeer *)peer
{
    self = [super init];
    if (self) {
        _owner = owner;
        _peer = peer;
    }
    return self;
}

- (void)attachToView:(UIView *)view bar:(TGLInputBar *)bar
{
    _view = view;
    _bar = bar;
    _panel = nil;                               /* a view that was unloaded and is back gets new ones */
    _start = nil;
    _commandTable = nil;
    _panelOpen = NO;
    [bar.botButton addTarget:self action:@selector(toggleTapped) forControlEvents:UIControlEventTouchUpInside];
    if (sPendingInput && [sPendingPeer isEqualToString:TGLBusyKey(_peer, 0, 0, 0)]) {
        bar.textView.text = sPendingInput;
        [bar textChanged];
        sPendingInput = sPendingPeer = nil;
    }
}

- (BOOL)isGroup
{
    TGLDialog *d = [TGLChats sharedChats].openInfo;
    return _peer.type != TGLPeerTypeUser && !d.broadcast;
}

- (BOOL)isBotChat
{
    TGLDialog *d = [TGLChats sharedChats].openInfo;
    if (!d) d = [[TGLChats sharedChats] dialogForPeer:_peer];
    return _peer.type == TGLPeerTypeUser && d.bot;
}

- (void)close
{
    _alert.delegate = nil;
    [_alert dismissWithClickedButtonIndex:_alert.cancelButtonIndex animated:NO];
    _alert = nil;
    _url = nil;
}

/* ---- the keyboard in place of the system one ---- */

- (CGFloat)panelHeightFull { return [_owner stickerPanelHeight]; }

- (CGFloat)panelHeight
{
    const tgl_markup *m = TGLMarkup(_kb);
    CGFloat full, want;
    if (!_panelOpen || !m) return 0;
    full = [self panelHeightFull];
    if (!(tgl_markup_flags(m) & TGL_MKF_RESIZE)) return full;
    want = tgl_markup_rows(m) * (kKeyH + kKeyGap) + kKeyGap;
    return MIN(want, full);
}

- (void)buildPanel
{
    const tgl_markup *m = TGLMarkup(_kb);
    CGFloat w = _panel.bounds.size.width, h = [self panelHeight], rowH, y = kKeyGap;
    int r, c, rows = tgl_markup_rows(m);
    for (UIView *v in [_panel.subviews copy]) if ([v isKindOfClass:[UIButton class]]) [v removeFromSuperview];
    _panelWidth = w;
    rowH = kKeyH;
    if (!(tgl_markup_flags(m) & TGL_MKF_RESIZE) && rows > 0)             /* the usual keyboard's size, shared by the rows */
        rowH = MAX(kKeyH, floor((h - kKeyGap) / rows) - kKeyGap);
    for (r = 0; r < rows; r++) {
        int n = tgl_markup_row_count(m, r);
        CGFloat each = (w - kKeyGap * (n + 1)) / n;
        for (c = 0; c < n; c++) {
            tgl_button bt;
            UIButton *b;
            if (!tgl_markup_button(m, r, c, &bt)) continue;
            b = [UIButton buttonWithType:UIButtonTypeCustom];
            b.frame = CGRectMake(floor(kKeyGap + c * (each + kKeyGap)), y, floor(each), rowH);
            b.tag = r * 100 + c;
            b.titleLabel.font = [UIFont boldSystemFontOfSize:n > 3 ? 13 : 16];
            b.titleLabel.lineBreakMode = NSLineBreakByTruncatingTail;
            b.titleLabel.shadowOffset = CGSizeMake(0, 1);
            b.titleEdgeInsets = UIEdgeInsetsMake(0, 4, 0, 4);
            [b setTitleColor:[UIColor colorWithWhite:0.12 alpha:1] forState:UIControlStateNormal];
            [b setTitleShadowColor:[UIColor whiteColor] forState:UIControlStateNormal];
            [b setTitle:TGLBotString(bt.text) forState:UIControlStateNormal];
            b.backgroundColor = [UIColor whiteColor];
            b.layer.cornerRadius = 6;
            b.layer.borderWidth = 1;
            b.layer.borderColor = [UIColor colorWithWhite:0.55 alpha:1].CGColor;
            [b setBackgroundImage:TGLBotBack([UIColor colorWithWhite:0.90 alpha:1], 0.6) forState:UIControlStateNormal];
            [b setBackgroundImage:TGLBotBack([UIColor colorWithWhite:0.72 alpha:1], 0) forState:UIControlStateHighlighted];
            b.clipsToBounds = NO;
            [b addTarget:self action:@selector(keyTapped:) forControlEvents:UIControlEventTouchUpInside];
            [_panel addSubview:b];
        }
        y += rowH + kKeyGap;
    }
    _panel.contentSize = CGSizeMake(w, y);
}

- (void)openPanel
{
    if (!_kb || !_view || !_bar) return;
    [_owner closeStickers];
    _panelOpen = YES;
    if (!_panel) {
        _panel = [[UIScrollView alloc] initWithFrame:CGRectMake(0, _view.bounds.size.height, _view.bounds.size.width, 0)];
        _panel.backgroundColor = [UIColor colorWithRed:0.74 green:0.76 blue:0.80 alpha:1];
        _panel.alwaysBounceVertical = NO;
    }
    [_view addSubview:_panel];
    _panel.frame = CGRectMake(0, _view.bounds.size.height - [self panelHeight], _view.bounds.size.width, [self panelHeight]);
    [self buildPanel];
    [_bar.textView resignFirstResponder];
    [self updateToggle];
    [_owner relayoutBarAnimated];
}

- (void)hidePanel
{
    if (!_panelOpen) return;
    _panelOpen = NO;
    [_panel removeFromSuperview];
    [self updateToggle];
    [_owner relayoutBarAnimated];
}

- (void)systemKeyboardOpens { [self hidePanel]; }

- (void)updateToggle
{
    UIButton *b = _bar.botButton;
    BOOL was = b.hidden;
    b.hidden = !_kb || _bar.blockedText != nil;
    [b setImage:TGLBotGlyph(_panelOpen) forState:UIControlStateNormal];
    b.accessibilityLabel = _panelOpen ? NSLocalizedString(@"a11y.keyboard", nil) : NSLocalizedString(@"bot.keyboard.a11y", nil);
    if (was != b.hidden) [_bar setNeedsLayout];
}

- (void)toggleTapped
{
    if (_panelOpen) {
        [self hidePanel];
        [_bar.textView becomeFirstResponder];
    } else {
        [self openPanel];
    }
}

- (void)layoutWithBarFrame:(CGRect)barFrame
{
    CGRect b = _view.bounds;
    CGFloat h = [self panelHeight];
    if (_panelOpen && _panel) {
        _panel.frame = CGRectMake(0, b.size.height - h, b.size.width, h);
        if (fabs(_panelWidth - b.size.width) > 0.5) [self buildPanel];
    }
    _start.frame = barFrame;
    [_view bringSubviewToFront:_start];
    if (_commandTable && !_commandTable.hidden) {
        CGFloat th = MIN([_shown count] * kCommandH, MIN(kCommandH * 4.5, MAX(barFrame.origin.y, 0)));
        _commandTable.frame = CGRectMake(0, barFrame.origin.y - th, b.size.width, th);
        [_view bringSubviewToFront:_commandTable];
    }
}

- (void)send:(NSString *)text replyTo:(int32_t)replyTo
{
    if ([TGLChats sharedChats].openPeer != _peer) return;
    [[TGLChats sharedChats] sendText:text replyTo:replyTo];
}

- (void)keyTapped:(UIButton *)b
{
    const tgl_markup *m = TGLMarkup(_kb);
    tgl_button bt;
    if (!m || !tgl_markup_button(m, (int)b.tag / 100, (int)b.tag % 100, &bt)) return;
    if (bt.type == TGL_BTN_TEXT) {
        BOOL once = (tgl_markup_flags(m) & TGL_MKF_SINGLE_USE) != 0;
        [self send:TGLBotString(bt.text) replyTo:[self isGroup] ? _kbID : 0];
        if (once) [self hidePanel];
    } else if (bt.type == TGL_BTN_PHONE) {
        _phoneReply = [self isGroup] ? _kbID : 0;
        [self ask:NSLocalizedString(@"bot.phone.title", nil) message:NSLocalizedString(@"bot.phone.ask", nil)
               ok:NSLocalizedString(@"bot.phone.share", nil) tag:kAlertPhone];
    } else {
        [_owner alertText:NSLocalizedString(@"bot.unsupported", nil)];
    }
}

- (void)messagesChanged
{
    TGLChats *chats = [TGLChats sharedChats];
    TGLScanContext ctx;
    tgl_markup_state st;
    NSArray *msgs;
    TGLMessage *kb = nil, *force = nil;
    if (chats.openPeer != _peer || !_view) return;
    msgs = chats.messages;
    ctx.messages = msgs;
    tgl_markup_scan(TGLScanMessage, &ctx, [msgs count], [self isGroup], &st);
    for (TGLMessage *m in msgs) {
        if (m.messageID == st.kb_id && st.kb_id) kb = m;
        if (m.messageID == st.force_id && st.force_id) force = m;
    }
    [self updateStart];
    if (kb.markup != _kb && ![kb.markup isEqualToData:_kb]) {
        _kb = kb.markup;
        if (_panelOpen) {
            if (_kb) [self buildPanel];
            else [self hidePanel];
        }
    }
    _kbID = kb.messageID;
    [self updateToggle];
    /* A keyboard not seen yet opens by itself, unless something is being typed or it was used already. */
    if (kb && kb.messageID != _seenKbID) {
        BOOL used = NO;
        _seenKbID = kb.messageID;
        if (tgl_markup_flags(TGLMarkup(_kb)) & TGL_MKF_SINGLE_USE)
            for (TGLMessage *m in msgs)
                if (m.outgoing && (m.messageID == 0 || m.messageID > kb.messageID)) used = YES;
        if (!used && ![_bar.textView.text length] && !_bar.blockedText) [self openPanel];
    } else if (_panelOpen) {
        [_owner relayoutBarAnimated];
    }
    if (force && force.messageID != _forceDone && !_bar.blockedText) {
        _forceDone = force.messageID;
        [_owner botReplyTo:force];
    }
}

/* ---- START ---- */

- (void)updateStart
{
    TGLChats *c = [TGLChats sharedChats];
    BOOL show = c.historyLoaded && [c.messages count] == 0 && [self isBotChat] && !_bar.blockedText;
    if (!show) {
        [_start removeFromSuperview];
        _start = nil;
        return;
    }
    if (_start) return;
    _start = [UIButton buttonWithType:UIButtonTypeCustom];
    [_start setBackgroundImage:TGLBotBack([UIColor colorWithRed:0.82 green:0.85 blue:0.90 alpha:1], 0.35) forState:UIControlStateNormal];
    [_start setTitle:NSLocalizedString(@"bot.start", nil) forState:UIControlStateNormal];
    [_start setTitleColor:[TGLTheme accentColor] forState:UIControlStateNormal];
    _start.titleLabel.font = [UIFont boldSystemFontOfSize:18];
    [_start addTarget:self action:@selector(startTapped) forControlEvents:UIControlEventTouchUpInside];
    _start.frame = _bar.frame;
    [_view addSubview:_start];
}

- (void)startTapped
{
    [_start removeFromSuperview];
    _start = nil;
    [self send:@"/start" replyTo:0];
}

/* ---- the commands, while a "/" is being typed ---- */

- (void)textChanged
{
    NSString *t = _bar.textView.text;
    __weak TGLBotsController *weak = self;
    if (_bar.editText || _bar.blockedText || ![t hasPrefix:@"/"] ||
        [t rangeOfCharacterFromSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]].location != NSNotFound ||
        !([self isBotChat] || [self isGroup])) {
        _commandTable.hidden = YES;
        return;
    }
    if (!_commandsAsked) {
        _commandsAsked = YES;
        [[TGLClient sharedClient] actionOp:TGLActionBot peerType:_peer.type peerID:_peer.peerID messageIDs:nil text:nil targetType:0
                                  targetID:0 flag:NO seconds:TGLBotOpCommands completion:^(id r, NSError *e) {
            TGLBotsController *s = weak;
            if (!s) return;
            if (e) { s->_commandsAsked = NO; return; }          /* offline: asked again at the next slash */
            s->_commands = [(TGLBotResult *)r commands];
            [s textChanged];
        }];
    }
    NSString *typed = [t substringFromIndex:1];
    NSMutableArray *match = [NSMutableArray array];
    for (TGLBotCommand *c in _commands)
        if (![typed length] || [c.command rangeOfString:typed options:NSCaseInsensitiveSearch | NSAnchoredSearch].location == 0)
            [match addObject:c];
    _shown = match;
    if (![_shown count]) {
        _commandTable.hidden = YES;
        return;
    }
    if (!_commandTable) {
        _commandTable = [[UITableView alloc] initWithFrame:CGRectZero style:UITableViewStylePlain];
        _commandTable.dataSource = self;
        _commandTable.delegate = self;
        _commandTable.rowHeight = kCommandH;
        [_view addSubview:_commandTable];
    }
    _commandTable.hidden = NO;
    [_commandTable reloadData];
    [self layoutWithBarFrame:_bar.frame];
}

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s { return (NSInteger)[_shown count]; }

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    UITableViewCell *cell = [tv dequeueReusableCellWithIdentifier:@"command"];
    TGLBotCommand *c = [_shown objectAtIndex:ip.row];
    if (!cell) {
        cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleSubtitle reuseIdentifier:@"command"];
        cell.textLabel.font = [UIFont boldSystemFontOfSize:14];
        cell.detailTextLabel.font = [UIFont systemFontOfSize:12];
    }
    cell.textLabel.text = [@"/" stringByAppendingString:c.command];
    cell.detailTextLabel.text = c.details;
    return cell;
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    TGLBotCommand *c = [_shown objectAtIndex:ip.row];
    [tv deselectRowAtIndexPath:ip animated:NO];
    _commandTable.hidden = YES;
    [self send:[@"/" stringByAppendingString:c.command] replyTo:0];
    _bar.textView.text = @"";
    [_owner textViewDidChange:_bar.textView];
}

/* ---- the buttons under a message ---- */

- (void)ask:(NSString *)title message:(NSString *)message ok:(NSString *)ok tag:(NSInteger)tag
{
    [self close];
    _alert = [[UIAlertView alloc] initWithTitle:title message:message delegate:self
                              cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil) otherButtonTitles:ok, nil];
    _alert.tag = tag;
    [_alert show];
}

/* The whole address first; only web addresses and public names go anywhere. */
- (void)askToOpen:(NSString *)address
{
    char name[33];
    int kind = tgl_markup_url_ok([address UTF8String], name);
    NSURL *url = kind == 1 ? [NSURL URLWithString:address]
               : kind == 2 ? [NSURL URLWithString:[@"https://t.me/" stringByAppendingString:TGLBotString(name)]] : nil;
    if (!url) {
        [_owner alertText:NSLocalizedString(@"bot.url.refused", nil)];
        return;
    }
    [self ask:NSLocalizedString(@"bot.url.title", nil) message:address ok:NSLocalizedString(@"chat.link.open", nil) tag:kAlertURL];
    _url = url;
}

- (void)alertView:(UIAlertView *)alert clickedButtonAtIndex:(NSInteger)index
{
    NSURL *url = _url;
    TGLConversationViewController *owner = _owner;
    __weak TGLConversationViewController *weak = _owner;
    if (alert != _alert) return;
    _alert = nil;
    _url = nil;
    if (index == alert.cancelButtonIndex || !owner) return;
    if (alert.tag == kAlertURL && url) {
        TGLLinksOpen(url, owner);
    } else if (alert.tag == kAlertPhone) {
        [[TGLClient sharedClient] actionOp:TGLActionBot peerType:_peer.type peerID:_peer.peerID messageIDs:nil text:nil targetType:0
                                  targetID:0 flag:NO seconds:TGLBotOpPhone completion:^(id r, NSError *e) { if (e) [weak alertError:e]; }];
    }
}

- (void)callback:(TGLMessage *)m row:(int)row column:(int)column
{
    __weak TGLBotsController *weak = self;
    NSString *key = TGLBusyKey(_peer, m.messageID, row, column);
    if (sBusy) return;                              /* one question at a time */
    sBusy = key;
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLBotsBusyNotification object:nil];
    [[TGLClient sharedClient] actionOp:TGLActionBot peerType:_peer.type peerID:_peer.peerID messageIDs:nil text:nil
                            targetType:row * 100 + column targetID:m.messageID flag:NO seconds:TGLBotOpCallback
                            completion:^(id r, NSError *e) {
        TGLBotsController *s = weak;
        sBusy = nil;
        [[NSNotificationCenter defaultCenter] postNotificationName:TGLBotsBusyNotification object:nil];
        if (s) [s answered:r error:e];
    }];
}

- (void)answered:(TGLBotResult *)r error:(NSError *)e
{
    if ([TGLChats sharedChats].openPeer != _peer) return;
    if (e) { [_owner alertError:e]; return; }
    if (r.timeout) return;
    if ([r.message length]) {
        if (r.alert) [_owner alertText:r.message];
        else [_owner showHint:r.message];
    }
    if ([r.url length] && !(r.alert && [r.message length])) [self askToOpen:r.url];      /* never two boxes at once */
}

/* "@bot query" into the field here, or in a chat to be picked. */
- (void)switchInline:(NSString *)text samePeer:(BOOL)same
{
    __weak TGLBotsController *weak = self;
    TGLForwardPickerViewController *pick;
    if (same) {
        _bar.textView.text = text;
        [_owner textViewDidChange:_bar.textView];
        [_bar.textView becomeFirstResponder];
        return;
    }
    pick = [[TGLForwardPickerViewController alloc] initWithHandler:^(TGLPeer *to) {
        TGLBotsController *s = weak;
        UIViewController *root = [[[UIApplication sharedApplication] keyWindow] rootViewController];
        if (!s) return;
        sPendingInput = [text copy];
        sPendingPeer = TGLBusyKey(to, 0, 0, 0);
        [s->_owner dismissViewControllerAnimated:YES completion:^{
            if ([root isKindOfClass:[TGLRootViewController class]]) [(TGLRootViewController *)root openChat:to];
        }];
    } cancel:^{
        TGLBotsController *s = weak;
        [s->_owner dismissViewControllerAnimated:YES completion:nil];
    }];
    [_bar.textView resignFirstResponder];
    if (TGLIsPad()) [TGLSheetNavigationController presentScreen:pick from:_owner];
    else [_owner presentViewController:[[UINavigationController alloc] initWithRootViewController:pick] animated:YES completion:nil];
}

- (void)tapButtonOfMessage:(TGLMessage *)msg row:(int)row column:(int)column
{
    const tgl_markup *m = TGLMarkup(msg.markup);
    tgl_button bt;
    NSString *data;
    if (!tgl_markup_button(m, row, column, &bt) || msg.messageID <= 0) return;
    data = bt.type == TGL_BTN_CALLBACK || bt.type == TGL_BTN_PROFILE ? @"" : TGLBotString((const char *)bt.data);
    [_bar.textView resignFirstResponder];
    switch (bt.type) {
    case TGL_BTN_CALLBACK:
        [self callback:msg row:row column:column];
        break;
    case TGL_BTN_URL:
    case TGL_BTN_URL_AUTH:                               /* a plain address: no login is granted */
        [self askToOpen:data];
        break;
    case TGL_BTN_COPY:
        [UIPasteboard generalPasteboard].string = data;
        [_owner showHint:NSLocalizedString(@"chat.copied", nil)];
        break;
    case TGL_BTN_SWITCH: {
        NSString *name = msg.botName;
        if (![name length]) { [_owner alertText:NSLocalizedString(@"bot.unsupported", nil)]; break; }
        [self switchInline:[NSString stringWithFormat:@"@%@ %@", name, data] samePeer:(bt.flags & TGL_BTNF_SAME_PEER) != 0];
        break;
    }
    case TGL_BTN_PROFILE: {
        uint64_t uid = 0;
        int i;
        for (i = 0; i < 8; i++) uid |= (uint64_t)bt.data[i] << (8 * i);
        [_owner openProfileOfPeer:[TGLPeer peerWithType:TGLPeerTypeUser peerID:(int64_t)uid]];
        break;
    }
    case TGL_BTN_DISABLED:
        break;
    default:
        [_owner alertText:NSLocalizedString(@"bot.unsupported", nil)];
        break;
    }
}
@end
