/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLCountryListViewController.m */
#import "TGLCountryListViewController.h"

@implementation TGLCountryListViewController {
    UITableView *_table;
    UISearchBar *_searchBar;
    UISearchDisplayController *_searchController;     /* must be retained by us */
    NSMutableArray *_sectionTitles;
    NSMutableArray *_sections;
    NSArray *_filtered;
    NSArray *_all;
}

@synthesize selectionHandler, selectedCountry, includeTest;

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.title = NSLocalizedString(@"country.title", nil);
    _all = [TGLCountries allCountriesIncludingTest:self.includeTest];
    [self buildSections];

    _table = [[UITableView alloc] initWithFrame:self.view.bounds style:UITableViewStylePlain];
    _table.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _table.dataSource = self;
    _table.delegate = self;
    [self.view addSubview:_table];

    _searchBar = [[UISearchBar alloc] initWithFrame:CGRectMake(0, 0, self.view.bounds.size.width, 44)];
    _searchBar.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    _searchBar.placeholder = NSLocalizedString(@"country.search", nil);
    _searchBar.autocapitalizationType = UITextAutocapitalizationTypeNone;
    _table.tableHeaderView = _searchBar;
    _searchController = [[UISearchDisplayController alloc] initWithSearchBar:_searchBar contentsController:self];
    _searchController.delegate = self;
    _searchController.searchResultsDataSource = self;
    _searchController.searchResultsDelegate = self;
}

static NSString *TGLFold(NSString *s)
{
    return [s stringByFoldingWithOptions:NSDiacriticInsensitiveSearch | NSCaseInsensitiveSearch locale:nil];
}

- (void)buildSections
{
    NSString *last = nil;
    NSMutableArray *cur = nil;
    _sectionTitles = [NSMutableArray array];
    _sections = [NSMutableArray array];
    for (TGLCountry *c in _all) {
        NSString *letter = [[c name] length] ? [[TGLFold([[c name] substringToIndex:1]) uppercaseString] copy] : @"#";
        if (![letter isEqualToString:last]) {
            cur = [NSMutableArray array];
            [_sections addObject:cur];
            [_sectionTitles addObject:letter];
            last = letter;
        }
        [cur addObject:c];
    }
}

- (BOOL)isSearch:(UITableView *)tv { return tv != _table; }

- (TGLCountry *)countryAtIndexPath:(NSIndexPath *)ip inTable:(UITableView *)tv
{
    return [self isSearch:tv] ? [_filtered objectAtIndex:ip.row] : [[_sections objectAtIndex:ip.section] objectAtIndex:ip.row];
}

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tv { return [self isSearch:tv] ? 1 : (NSInteger)[_sections count]; }

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s
{
    return [self isSearch:tv] ? (NSInteger)[_filtered count] : (NSInteger)[[_sections objectAtIndex:s] count];
}

- (NSString *)tableView:(UITableView *)tv titleForHeaderInSection:(NSInteger)s
{
    return [self isSearch:tv] ? nil : [_sectionTitles objectAtIndex:s];
}

- (NSArray *)sectionIndexTitlesForTableView:(UITableView *)tv { return [self isSearch:tv] ? nil : _sectionTitles; }

- (NSInteger)tableView:(UITableView *)tv sectionForSectionIndexTitle:(NSString *)title atIndex:(NSInteger)index { return index; }

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    static NSString *ident = @"country";
    UITableViewCell *cell = [tv dequeueReusableCellWithIdentifier:ident];
    TGLCountry *c = [self countryAtIndexPath:ip inTable:tv];
    if (!cell) cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleValue1 reuseIdentifier:ident];
    cell.textLabel.text = [c name];
    cell.detailTextLabel.text = [@"+" stringByAppendingString:[c code]];
    cell.accessoryType = (self.selectedCountry && [[self.selectedCountry iso] isEqualToString:[c iso]])
                         ? UITableViewCellAccessoryCheckmark : UITableViewCellAccessoryNone;
    return cell;
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    TGLCountry *c = [self countryAtIndexPath:ip inTable:tv];
    [tv deselectRowAtIndexPath:ip animated:YES];
    if (self.selectionHandler) self.selectionHandler(c);
    [self.navigationController popViewControllerAnimated:YES];
}

- (BOOL)searchDisplayController:(UISearchDisplayController *)controller shouldReloadTableForSearchString:(NSString *)searchString
{
    NSString *q = TGLFold([searchString length] ? searchString : @"");
    NSString *digits = [q hasPrefix:@"+"] ? [q substringFromIndex:1] : q;
    NSMutableArray *out = [NSMutableArray array];
    for (TGLCountry *c in _all) {
        if (![q length] || [TGLFold([c name]) rangeOfString:q].location != NSNotFound ||
            ([digits length] && [[c code] hasPrefix:digits]))
            [out addObject:c];
    }
    _filtered = out;
    return YES;
}

@end
