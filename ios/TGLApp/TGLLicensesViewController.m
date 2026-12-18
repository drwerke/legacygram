/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLLicensesViewController.m */
#import "TGLLicensesViewController.h"
#import "TGLTheme.h"

@implementation TGLLicensesViewController

- (id)init
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) self.title = NSLocalizedString(@"licenses.title", nil);
    return self;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.view.backgroundColor = [TGLTheme backgroundColor];
    UITextView *text = [[UITextView alloc] initWithFrame:self.view.bounds];
    text.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    text.editable = NO;
    text.font = [UIFont systemFontOfSize:14];
    text.backgroundColor = [UIColor clearColor];
    text.text = NSLocalizedString(@"licenses.body", nil);
    [self.view addSubview:text];
}

@end
