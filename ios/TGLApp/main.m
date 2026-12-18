/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import <UIKit/UIKit.h>
#import "TGLAppDelegate.h"
#import "TGLLanguage.h"

int main(int argc, char *argv[])
{
    @autoreleasepool {
        [TGLLanguage install];          /* language override and English fallback: before any string is looked up */
        return UIApplicationMain(argc, argv, nil, NSStringFromClass([TGLAppDelegate class]));
    }
}
