/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLDiagnosticsViewController.m */
#import "TGLDiagnosticsViewController.h"
#import "TGLDiagnostics.h"
#import "TGLNotifier.h"
#import "TGLTheme.h"

@implementation TGLDiagnosticsViewController {
    UITextView *_text;
    NSTimer *_timer;
    UIBarButtonItem *_switch;
}

- (id)init
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) self.title = NSLocalizedString(@"notifications.diagnostics", nil);
    return self;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.view.backgroundColor = [TGLTheme backgroundColor];
    _text = [[UITextView alloc] initWithFrame:self.view.bounds];
    _text.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _text.editable = NO;
    _text.font = [UIFont fontWithName:@"Courier" size:11];
    _text.backgroundColor = [UIColor clearColor];
    [self.view addSubview:_text];
    self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"diag.copy", nil)
        style:UIBarButtonItemStyleBordered target:self action:@selector(copyReport)];
    _switch = [[UIBarButtonItem alloc] initWithTitle:@" " style:UIBarButtonItemStyleBordered target:self action:@selector(toggle)];
    self.toolbarItems = [NSArray arrayWithObjects:
        [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"diag.testbutton", nil) style:UIBarButtonItemStyleBordered
                                        target:self action:@selector(test)],
        [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemFlexibleSpace target:nil action:nil],
        _switch,
        [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemFlexibleSpace target:nil action:nil],
        [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"diag.reset", nil) style:UIBarButtonItemStyleBordered
                                        target:self action:@selector(reset)], nil];
    [self refresh];
}

- (void)viewWillAppear:(BOOL)animated
{
    [super viewWillAppear:animated];
    [self.navigationController setToolbarHidden:NO animated:animated];
    [self refresh];
    _timer = [NSTimer scheduledTimerWithTimeInterval:2 target:self selector:@selector(refresh) userInfo:nil repeats:YES];
}

- (void)viewWillDisappear:(BOOL)animated
{
    [super viewWillDisappear:animated];
    [_timer invalidate];
    _timer = nil;
    [self.navigationController setToolbarHidden:YES animated:animated];
}

- (void)refresh
{
    CGPoint off = _text.contentOffset;
    _text.text = [[TGLDiagnostics shared] report];
    _switch.title = [TGLDiagnostics shared].enabled ? NSLocalizedString(@"diag.turnoff", nil) : NSLocalizedString(@"diag.turnon", nil);
    _text.contentOffset = off;
}

- (void)copyReport { [UIPasteboard generalPasteboard].string = [[TGLDiagnostics shared] report]; }
- (void)toggle { [TGLDiagnostics shared].enabled = ![TGLDiagnostics shared].enabled; [self refresh]; }
- (void)test { [[TGLNotifier sharedNotifier] scheduleTestNotification]; [self refresh]; }
- (void)reset { [[TGLDiagnostics shared] reset]; [self refresh]; }

@end
