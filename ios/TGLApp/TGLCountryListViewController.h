/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLCountryListViewController: searchable, sectioned list of countries with calling codes. */
#import <UIKit/UIKit.h>
#import "TGLCountries.h"

@interface TGLCountryListViewController : UIViewController <UITableViewDataSource, UITableViewDelegate,
                                                           UISearchDisplayDelegate, UISearchBarDelegate>
@property (nonatomic, copy) void (^selectionHandler)(TGLCountry *country);
@property (nonatomic, strong) TGLCountry *selectedCountry;
@property (nonatomic) BOOL includeTest;
@end
