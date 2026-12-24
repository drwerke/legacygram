/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See TGLPollViewControllers.h. The form keeps its few cells: nothing is reused, so a field keeps its text. */
#import "TGLPollViewControllers.h"
#import "TGLErrorText.h"
#import "TGLSeen.h"
#import "TGLChats.h"

enum { kSectionQuestion = 0, kSectionOptions, kSectionKind, kSectionSolution };
static const NSInteger kQuestionTag = 1000, kSolutionTag = 1001;

@implementation TGLPollCreateViewController {
    TGLPeer *_peer;
    BOOL _broadcast, _sending;
    int32_t _replyTo;
    void (^_sent)(void);
    UITableViewCell *_questionCell, *_solutionCell;
    NSMutableArray *_optionCells;              /* TGL_POLL_NEW_MAX of them; the first _shown are on screen */
    UITableViewCell *_anonymousCell, *_multipleCell, *_quizCell;
    UISwitch *_anonymous, *_multiple, *_quiz;
    NSInteger _shown, _correct;                /* _correct: index of the field marked right, -1 none */
    int64_t _randomID;
}

- (id)initWithPeer:(TGLPeer *)peer broadcast:(BOOL)broadcast replyTo:(int32_t)replyTo sent:(void (^)(void))sent
{
    self = [super initWithStyle:UITableViewStyleGrouped];
    if (self) {
        _peer = peer;
        _broadcast = broadcast;
        _replyTo = replyTo;
        _sent = [sent copy];
        _shown = TGL_POLL_NEW_MIN;
        _correct = -1;
    }
    return self;
}

- (UITableViewCell *)fieldCell:(NSString *)placeholder tag:(NSInteger)tag
{
    UITableViewCell *cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:nil];
    UITextField *f = [[UITextField alloc] initWithFrame:CGRectMake(10, 0, cell.contentView.bounds.size.width - 20, 44)];
    f.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    f.contentVerticalAlignment = UIControlContentVerticalAlignmentCenter;
    f.font = [UIFont systemFontOfSize:16];
    f.placeholder = placeholder;
    f.clearButtonMode = UITextFieldViewModeWhileEditing;
    f.returnKeyType = tag == kSolutionTag ? UIReturnKeyDone : UIReturnKeyNext;
    f.delegate = self;
    f.tag = tag;
    f.accessibilityLabel = placeholder;
    [f addTarget:self action:@selector(textChanged:) forControlEvents:UIControlEventEditingChanged];
    cell.selectionStyle = UITableViewCellSelectionStyleNone;
    [cell.contentView addSubview:f];
    return cell;
}

- (UITableViewCell *)switchCell:(NSString *)title on:(BOOL)on toggle:(UISwitch *__strong *)out
{
    UITableViewCell *cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:nil];
    UISwitch *s = [[UISwitch alloc] initWithFrame:CGRectZero];
    s.on = on;
    s.accessibilityLabel = title;
    [s addTarget:self action:@selector(switched:) forControlEvents:UIControlEventValueChanged];
    cell.textLabel.text = title;
    cell.textLabel.font = [UIFont boldSystemFontOfSize:15];
    cell.accessoryView = s;
    cell.selectionStyle = UITableViewCellSelectionStyleNone;
    *out = s;
    return cell;
}

static UITextField *TGLFieldIn(UITableViewCell *cell)
{
    for (UIView *v in cell.contentView.subviews)
        if ([v isKindOfClass:[UITextField class]]) return (UITextField *)v;
    return nil;
}

- (void)viewDidLoad
{
    NSInteger i;
    [super viewDidLoad];
    self.title = NSLocalizedString(@"poll.new.title", nil);
    self.navigationItem.leftBarButtonItem = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemCancel
                                                                                          target:self action:@selector(cancelTapped)];
    if (!_optionCells) {
        _questionCell = [self fieldCell:NSLocalizedString(@"poll.new.question", nil) tag:kQuestionTag];
        _optionCells = [NSMutableArray array];
        for (i = 0; i < TGL_POLL_NEW_MAX; i++)
            [_optionCells addObject:[self fieldCell:[NSString stringWithFormat:NSLocalizedString(@"poll.new.option", nil), (long)(i + 1)] tag:i]];
        _anonymousCell = [self switchCell:NSLocalizedString(@"poll.new.anonymous", nil) on:YES toggle:&_anonymous];
        _multipleCell = [self switchCell:NSLocalizedString(@"poll.new.multiple", nil) on:NO toggle:&_multiple];
        _quizCell = [self switchCell:NSLocalizedString(@"poll.new.quiz", nil) on:NO toggle:&_quiz];
        _solutionCell = [self fieldCell:NSLocalizedString(@"poll.new.solution", nil) tag:kSolutionTag];
    }
    [self updateSend];
}

- (void)viewDidAppear:(BOOL)animated
{
    [super viewDidAppear:animated];
    [TGLFieldIn(_questionCell) becomeFirstResponder];
}

- (void)cancelTapped { [self dismissViewControllerAnimated:YES completion:nil]; }

static NSString *TGLTrimmed(UITableViewCell *cell)
{
    NSString *t = TGLFieldIn(cell).text;
    return t ? [t stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]] : @"";
}

/* The options that have a text, and where the right one is among them (-1: not marked). */
- (NSArray *)options:(NSInteger *)correct
{
    NSMutableArray *a = [NSMutableArray array];
    NSInteger i;
    *correct = -1;
    for (i = 0; i < _shown; i++) {
        NSString *t = TGLTrimmed([_optionCells objectAtIndex:(NSUInteger)i]);
        if (![t length]) continue;
        if (i == _correct) *correct = (NSInteger)[a count];
        [a addObject:t];
    }
    return a;
}

- (void)updateSend
{
    NSInteger correct;
    NSArray *a = [self options:&correct];
    BOOL ok = [TGLTrimmed(_questionCell) length] && [a count] >= TGL_POLL_NEW_MIN && (!_quiz.on || correct >= 0);
    if (_sending) {
        UIActivityIndicatorView *spin = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleWhite];
        [spin startAnimating];
        self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithCustomView:spin];
    } else {
        UIBarButtonItem *send = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"poll.new.send", nil)
                                                                 style:UIBarButtonItemStyleDone target:self action:@selector(sendTapped)];
        send.enabled = ok;
        self.navigationItem.rightBarButtonItem = send;
    }
}

/* A new empty field appears when the last one is used. */
- (void)textChanged:(UITextField *)f
{
    _randomID = 0;                             /* another content is another poll */
    if (f.tag == _shown - 1 && [f.text length] && _shown < TGL_POLL_NEW_MAX) {
        _shown++;
        [self.tableView insertRowsAtIndexPaths:[NSArray arrayWithObject:[NSIndexPath indexPathForRow:_shown - 1 inSection:kSectionOptions]]
                              withRowAnimation:UITableViewRowAnimationFade];
    }
    [self updateSend];
}

- (BOOL)textField:(UITextField *)f shouldChangeCharactersInRange:(NSRange)range replacementString:(NSString *)s
{
    NSUInteger max = f.tag == kQuestionTag ? TGL_POLL_NEW_QUESTION : f.tag == kSolutionTag ? TGL_POLL_NEW_SOLUTION : TGL_POLL_NEW_OPTION;
    NSUInteger now = [f.text length] - range.length + [s length];
    return now <= max || now <= [f.text length];
}

- (BOOL)textFieldShouldReturn:(UITextField *)f
{
    NSInteger next = f.tag == kQuestionTag ? 0 : f.tag == kSolutionTag ? -1 : f.tag + 1;
    if (next >= 0 && next < _shown) [TGLFieldIn([_optionCells objectAtIndex:(NSUInteger)next]) becomeFirstResponder];
    else [f resignFirstResponder];
    return NO;
}

- (void)markTapped:(UIButton *)b
{
    _correct = b.tag;
    _randomID = 0;
    [self updateMarks];
    [self updateSend];
}

/* In quiz mode every option has a round button at its left that says which answer is the right one. */
- (void)updateMarks
{
    NSInteger i;
    for (i = 0; i < TGL_POLL_NEW_MAX; i++) {
        UITableViewCell *cell = [_optionCells objectAtIndex:(NSUInteger)i];
        UITextField *f = TGLFieldIn(cell);
        if (!_quiz.on) {
            f.leftView = nil;
            continue;
        }
        UIButton *b = [UIButton buttonWithType:UIButtonTypeCustom];
        b.frame = CGRectMake(0, 0, 36, 44);
        b.tag = i;
        b.titleLabel.font = [UIFont systemFontOfSize:22];
        [b setTitle:i == _correct ? @"\u25C9" : @"\u25CB" forState:UIControlStateNormal];
        [b setTitleColor:i == _correct ? [UIColor colorWithRed:0.24 green:0.60 blue:0.22 alpha:1] : [UIColor grayColor] forState:UIControlStateNormal];
        b.accessibilityLabel = NSLocalizedString(@"poll.a11y.correct", nil);
        b.accessibilityTraits = UIAccessibilityTraitButton | (i == _correct ? UIAccessibilityTraitSelected : 0);
        [b addTarget:self action:@selector(markTapped:) forControlEvents:UIControlEventTouchUpInside];
        f.leftView = b;
        f.leftViewMode = UITextFieldViewModeAlways;
    }
}

- (void)switched:(UISwitch *)s
{
    BOOL hadSolution = [self numberOfSectionsInTableView:self.tableView] > kSectionSolution;
    _randomID = 0;
    if (s == _quiz && _quiz.on) _multiple.on = NO;                    /* a quiz has one right answer */
    if (s == _multiple && _multiple.on) _quiz.on = NO;
    [self updateMarks];
    if (hadSolution != _quiz.on) {
        NSIndexSet *set = [NSIndexSet indexSetWithIndex:kSectionSolution];
        if (_quiz.on) [self.tableView insertSections:set withRowAnimation:UITableViewRowAnimationFade];
        else [self.tableView deleteSections:set withRowAnimation:UITableViewRowAnimationFade];
    }
    [self updateSend];
}

- (void)sendTapped
{
    NSInteger correct;
    NSArray *a = [self options:&correct];
    __weak TGLPollCreateViewController *weak = self;
    [self.view endEditing:YES];
    _sending = YES;
    self.tableView.userInteractionEnabled = NO;
    [self updateSend];
    TGLPollSendNew(_peer, TGLTrimmed(_questionCell), a, _broadcast || _anonymous.on, _multiple.on, _quiz.on, MAX(correct, 0),
                   _quiz.on ? TGLTrimmed(_solutionCell) : @"", _replyTo, _randomID, ^(int64_t rid, NSError *error) {
        [weak sendDone:error randomID:rid];
    });
}

- (void)sendDone:(NSError *)error randomID:(int64_t)rid
{
    _sending = NO;
    _randomID = rid;
    self.tableView.userInteractionEnabled = YES;
    [self updateSend];
    if (!error) {
        if (_sent) _sent();
        [self dismissViewControllerAnimated:YES completion:nil];
        return;
    }
    [[[UIAlertView alloc] initWithTitle:NSLocalizedString(@"app.name", nil) message:[TGLErrorText messageForError:error]
                               delegate:nil cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil] show];
}

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tv
{
    return _quiz.on ? kSectionSolution + 1 : kSectionSolution;
}

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)section
{
    if (section == kSectionOptions) return _shown;
    if (section == kSectionKind) return _broadcast ? 2 : 3;
    return 1;
}

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)path
{
    if (path.section == kSectionQuestion) return _questionCell;
    if (path.section == kSectionOptions) return [_optionCells objectAtIndex:(NSUInteger)path.row];
    if (path.section == kSectionSolution) return _solutionCell;
    if (_broadcast) return path.row == 0 ? _multipleCell : _quizCell;
    return path.row == 0 ? _anonymousCell : path.row == 1 ? _multipleCell : _quizCell;
}

- (NSString *)tableView:(UITableView *)tv titleForHeaderInSection:(NSInteger)section
{
    return section == kSectionOptions ? NSLocalizedString(@"poll.new.options", nil) : nil;
}
@end

/* ---- who voted ---- */

#define TGL_VOTES_PAGE_ROW 1

@implementation TGLPollVotesViewController {
    TGLPoll *_poll;
    TGLPeer *_peer;
    int32_t _messageID;
    NSMutableArray *_readers, *_next;          /* per option: TGLSeenReader; the next page's offset, "" none, NSNull loading */
}

- (id)initWithPoll:(TGLPoll *)poll messageID:(int32_t)messageID peer:(TGLPeer *)peer
{
    self = [super initWithStyle:UITableViewStyleGrouped];
    if (self) {
        _poll = poll;
        _peer = peer;
        _messageID = messageID;
    }
    return self;
}

- (void)viewDidLoad
{
    NSUInteger i;
    [super viewDidLoad];
    self.title = NSLocalizedString(@"poll.view_results", nil);
    if (_readers) return;
    _readers = [NSMutableArray array];
    _next = [NSMutableArray array];
    for (i = 0; i < [_poll.options count]; i++) {
        [_readers addObject:[NSMutableArray array]];
        [_next addObject:@""];
    }
    for (i = 0; i < [_poll.options count]; i++)
        if ([[_poll.options objectAtIndex:i] voters] > 0) [self load:i offset:@""];
}

- (void)load:(NSUInteger)option offset:(NSString *)offset
{
    __weak TGLPollVotesViewController *weak = self;
    [_next replaceObjectAtIndex:option withObject:[NSNull null]];
    TGLPollVotersLoad(_peer, _messageID, (NSInteger)option, offset, ^(NSArray *readers, NSString *next, NSError *error) {
        [weak loaded:option readers:readers next:error ? offset : next error:error];
    });
}

- (void)loaded:(NSUInteger)option readers:(NSArray *)readers next:(NSString *)next error:(NSError *)error
{
    NSMutableArray *a = [_readers objectAtIndex:option];
    [a addObjectsFromArray:readers];
    [_next replaceObjectAtIndex:option withObject:next];
    [self.tableView reloadData];
    if (error && ![TGLErrorText isHandledGlobally:error])
        [[[UIAlertView alloc] initWithTitle:NSLocalizedString(@"app.name", nil) message:[TGLErrorText messageForError:error]
                                   delegate:nil cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil] show];
}

/* The row under the voters: "Load more" or "Loading". */
- (BOOL)hasTail:(NSInteger)section
{
    id n = [_next objectAtIndex:(NSUInteger)section];
    return n == [NSNull null] || [n length] > 0;
}

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tv { return (NSInteger)[_poll.options count]; }

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)section
{
    return (NSInteger)[[_readers objectAtIndex:(NSUInteger)section] count] + ([self hasTail:section] ? TGL_VOTES_PAGE_ROW : 0);
}

- (NSString *)tableView:(UITableView *)tv titleForHeaderInSection:(NSInteger)section
{
    TGLPollOption *o = [_poll.options objectAtIndex:(NSUInteger)section];
    return [NSString stringWithFormat:@"%@ \u2014 %ld%%", o.text, (long)o.percent];
}

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)path
{
    UITableViewCell *cell = [tv dequeueReusableCellWithIdentifier:@"v"];
    NSArray *a = [_readers objectAtIndex:(NSUInteger)path.section];
    if (!cell) cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"v"];
    if ((NSUInteger)path.row < [a count]) {
        TGLSeenReader *x = [a objectAtIndex:(NSUInteger)path.row];
        cell.textLabel.text = [x.info.title length] ? x.info.title : NSLocalizedString(@"chat.someone", nil);
        cell.textLabel.textColor = [UIColor blackColor];
        cell.selectionStyle = UITableViewCellSelectionStyleNone;
    } else {
        BOOL loading = [_next objectAtIndex:(NSUInteger)path.section] == [NSNull null];
        cell.textLabel.text = loading ? NSLocalizedString(@"chat.reply.loading", nil) : NSLocalizedString(@"poll.more", nil);
        cell.textLabel.textColor = [UIColor grayColor];
        cell.selectionStyle = loading ? UITableViewCellSelectionStyleNone : UITableViewCellSelectionStyleBlue;
    }
    return cell;
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)path
{
    NSUInteger s = (NSUInteger)path.section;
    id next = [_next objectAtIndex:s];
    [tv deselectRowAtIndexPath:path animated:YES];
    if ((NSUInteger)path.row >= [[_readers objectAtIndex:s] count] && next != [NSNull null]) {
        [self load:s offset:next];
        [tv reloadData];
    }
}
@end
