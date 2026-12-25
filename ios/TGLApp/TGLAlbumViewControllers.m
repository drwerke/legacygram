/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLAlbumViewControllers.m */
#import "TGLAlbumViewControllers.h"
#import "TGLClient.h"
#import "TGLPhotoPrep.h"
#import "TGLOnceButton.h"
#import "TGLSendFiles.h"
#import <AssetsLibrary/AssetsLibrary.h>
#import <QuartzCore/QuartzCore.h>
#include "tgl_chats.h"

@implementation TGLAlbumItem
@synthesize jpeg, video, ttl;
- (void)discard
{
    if ([jpeg length]) memset([jpeg mutableBytes], 0, [jpeg length]);
    if (video) [TGLSendFiles remove:video.path];
    jpeg = nil;
    video = nil;
}
@end

static BOOL TGLIsVideo(ALAsset *a) { return [[a valueForProperty:ALAssetPropertyType] isEqual:ALAssetTypeVideo]; }

static NSString *TGLDuration(ALAsset *a)
{
    long s = (long)([[a valueForProperty:ALAssetPropertyDuration] doubleValue] + 0.5);
    return [NSString stringWithFormat:@"%ld:%02ld", s / 60, s % 60];
}

/* ---- one item, large ------------------------------------------------------------------------------------ */

@interface TGLAlbumLookViewController : UIViewController
- (id)initWithAsset:(ALAsset *)asset;
@end

@implementation TGLAlbumLookViewController {
    ALAsset *_asset;
}

- (id)initWithAsset:(ALAsset *)asset
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) _asset = asset;
    return self;
}

/* The screen-sized picture the system keeps (for a video, its first frame): nothing large is decoded. */
- (void)viewDidLoad
{
    UIImageView *v;
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor blackColor];
    v = [[UIImageView alloc] initWithFrame:self.view.bounds];
    v.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    v.contentMode = UIViewContentModeScaleAspectFit;
    v.image = [UIImage imageWithCGImage:[[_asset defaultRepresentation] fullScreenImage]];
    [self.view addSubview:v];
    if (TGLIsVideo(_asset)) self.title = TGLDuration(_asset);
}
@end

/* ---- the choice ------------------------------------------------------------------------------------------ */

@interface TGLAlbumReviewViewController : UIViewController <UITableViewDataSource, UITableViewDelegate, UITextFieldDelegate>
- (id)initWithAssets:(NSMutableArray *)assets picker:(TGLAlbumPickerViewController *)picker;
@end

@implementation TGLAlbumReviewViewController {
    NSMutableArray *_assets;                    /* the picker's own list: what is removed here is unchosen there too */
    __weak TGLAlbumPickerViewController *_picker;
    UITableView *_table;
    UITextField *_field;
    UILabel *_status;
    NSMutableArray *_done;                      /* TGLAlbumItem */
    TGLVideoPrep *_prep;
    BOOL _busy;
    NSUInteger _token;
    TGLOnceButton *_once;
}

- (id)initWithAssets:(NSMutableArray *)assets picker:(TGLAlbumPickerViewController *)picker
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        _assets = assets;
        _picker = picker;
        self.title = NSLocalizedString(@"album.review.title", nil);
    }
    return self;
}

- (void)viewDidLoad
{
    UIView *head;
    CGFloat W;
    [super viewDidLoad];
    W = self.view.bounds.size.width;
    _table = [[UITableView alloc] initWithFrame:self.view.bounds style:UITableViewStylePlain];
    _table.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _table.dataSource = self;
    _table.delegate = self;
    _table.rowHeight = 64;
    [self.view addSubview:_table];
    head = [[UIView alloc] initWithFrame:CGRectMake(0, 0, W, 68)];
    _field = [[UITextField alloc] initWithFrame:CGRectMake(10, 8, W - 20, 31)];
    _field.borderStyle = UITextBorderStyleRoundedRect;
    _field.placeholder = NSLocalizedString(@"photo.preview.caption", nil);
    _field.returnKeyType = UIReturnKeyDone;
    _field.delegate = self;
    _field.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    [head addSubview:_field];
    if (_picker.allowsOnce && [_assets count] == 1) {
        _field.frame = CGRectMake(10, 8, W - 28 - TGL_ONCE_SIDE, 31);
        _once = [[TGLOnceButton alloc] initWithFrame:CGRectMake(W - 10 - TGL_ONCE_SIDE, 7, TGL_ONCE_SIDE, TGL_ONCE_SIDE)];
        _once.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin;
        [head addSubview:_once];
    }
    _status = [[UILabel alloc] initWithFrame:CGRectMake(10, 44, W - 20, 20)];
    _status.font = [UIFont systemFontOfSize:13];
    _status.textColor = [UIColor grayColor];
    _status.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    _status.text = NSLocalizedString(@"album.review.hint", nil);
    [head addSubview:_status];
    _table.tableHeaderView = head;
    self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"chat.send", nil)
                                                 style:UIBarButtonItemStyleDone target:self action:@selector(sendTapped)];
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

- (BOOL)textFieldShouldReturn:(UITextField *)f { [f resignFirstResponder]; return YES; }

- (BOOL)textField:(UITextField *)f shouldChangeCharactersInRange:(NSRange)r replacementString:(NSString *)s
{
    return [f.text length] - r.length + [s length] <= TGL_CHATS_MAX_CAPTION;
}

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s { return (NSInteger)[_assets count]; }

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    UITableViewCell *c = [tv dequeueReusableCellWithIdentifier:@"item"];
    ALAsset *a = [_assets objectAtIndex:ip.row];
    if (!c) c = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"item"];
    c.imageView.image = [UIImage imageWithCGImage:[a thumbnail]];
    c.textLabel.text = [NSString stringWithFormat:TGLIsVideo(a) ? NSLocalizedString(@"album.item.video", nil) : NSLocalizedString(@"album.item.photo", nil),
                        (long)ip.row + 1];
    c.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
    return c;
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    [tv deselectRowAtIndexPath:ip animated:YES];
    if (_busy) return;
    [_field resignFirstResponder];
    [self.navigationController pushViewController:[[TGLAlbumLookViewController alloc] initWithAsset:[_assets objectAtIndex:ip.row]]
                                         animated:YES];
}

- (BOOL)tableView:(UITableView *)tv canEditRowAtIndexPath:(NSIndexPath *)ip { return !_busy; }

- (NSString *)tableView:(UITableView *)tv titleForDeleteConfirmationButtonForRowAtIndexPath:(NSIndexPath *)ip
{
    return NSLocalizedString(@"album.remove", nil);
}

- (void)tableView:(UITableView *)tv commitEditingStyle:(UITableViewCellEditingStyle)style forRowAtIndexPath:(NSIndexPath *)ip
{
    if (style != UITableViewCellEditingStyleDelete || _busy) return;
    [_assets removeObjectAtIndex:ip.row];
    [tv reloadData];                                   /* the numbers of the ones below change */
    if (![_assets count]) [self.navigationController popViewControllerAnimated:YES];
}

- (void)stop
{
    _token++;
    [_prep cancel];
    _prep = nil;
    for (TGLAlbumItem *i in _done) [i discard];
    _done = nil;
    _busy = NO;
    _once.enabled = YES;
}

- (void)viewDidDisappear:(BOOL)animated
{
    [super viewDidDisappear:animated];
    if (_busy) [self stop];                            /* Back, Cancel, or the whole screen dismissed from outside */
}

- (void)sendTapped
{
    if (_busy || ![_assets count]) return;
    [_field resignFirstResponder];
    [_once dismissChoices];
    _once.enabled = NO;
    _busy = YES;
    _done = [NSMutableArray array];
    self.navigationItem.rightBarButtonItem.enabled = NO;
    [_table setEditing:NO animated:NO];
    [self prepareNext];
}

- (void)failPreparing:(NSString *)message
{
    [self stop];
    self.navigationItem.rightBarButtonItem.enabled = YES;
    _status.text = NSLocalizedString(@"album.review.hint", nil);
    [[[UIAlertView alloc] initWithTitle:NSLocalizedString(@"app.name", nil) message:message delegate:nil
                      cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil] show];
}

/* One item at a time: a 3GS has no memory for two pictures being decoded. */
- (void)prepareNext
{
    NSUInteger n = [_done count], token = _token;
    ALAsset *a;
    NSURL *url;
    __weak TGLAlbumReviewViewController *weak = self;
    if (n == [_assets count]) {
        NSArray *items = _done;
        TGLAlbumPickerViewController *p = _picker;
        _done = nil;
        _busy = NO;
        if (_once && [items count] == 1) ((TGLAlbumItem *)[items objectAtIndex:0]).ttl = _once.ttl;
        if (p.onDone) p.onDone(items, _field.text ? _field.text : @"");
        else for (TGLAlbumItem *i in items) [i discard];
        p.onDone = nil;
        return;
    }
    _status.text = [NSString stringWithFormat:NSLocalizedString(@"album.preparing", nil), (long)n + 1, (long)[_assets count]];
    a = [_assets objectAtIndex:n];
    url = [a valueForProperty:ALAssetPropertyAssetURL];
    if (TGLIsVideo(a)) {
        _prep = [[TGLVideoPrep alloc] init];
        [_prep exportURL:url completion:^(TGLOutVideo *video, BOOL tooBig) {
            TGLAlbumReviewViewController *s = weak;
            TGLAlbumItem *item;
            if (!s || s->_token != token) { [TGLSendFiles remove:video.path]; return; }
            s->_prep = nil;
            if (!video) { [s failPreparing:tooBig ? NSLocalizedString(@"album.video_too_big", nil) : NSLocalizedString(@"album.prepare_failed", nil)]; return; }
            item = [[TGLAlbumItem alloc] init];
            item.video = video;
            [s->_done addObject:item];
            [s prepareNext];
        }];
    } else {
        [TGLPhotoPrep prepareFromAssetURL:url fallbackImage:nil completion:^(NSMutableData *jpeg, CGSize size, NSInteger err) {
            TGLAlbumReviewViewController *s = weak;
            TGLAlbumItem *item = [[TGLAlbumItem alloc] init];
            item.jpeg = jpeg;
            if (!s || s->_token != token) { [item discard]; return; }
            if (!jpeg) { [s failPreparing:NSLocalizedString(@"album.prepare_failed", nil)]; return; }
            [s->_done addObject:item];
            [s prepareNext];
        }];
    }
}

@end

/* ---- the library ----------------------------------------------------------------------------------------- */

#define TGL_TILES_TAG 100

@implementation TGLAlbumPickerViewController {
    ALAssetsLibrary *_library;                  /* the assets live only as long as it does */
    NSMutableArray *_assets, *_chosen;          /* all, newest first; chosen, in the order they were chosen */
    UITableView *_table;
    UILabel *_note;
    BOOL _videos, _loaded;
    NSInteger _perRow;
}
@synthesize onDone = _onDone, allowsOnce = _allowsOnce;

- (id)initWithVideos:(BOOL)videos
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        _videos = videos;
        _assets = [NSMutableArray array];
        _chosen = [NSMutableArray array];
        self.title = NSLocalizedString(@"album.title", nil);
        [nc addObserver:self selector:@selector(cancelTapped) name:TGLClientLoggedOutNotification object:nil];
        [nc addObserver:self selector:@selector(cancelTapped) name:TGLClientEnvironmentDidChangeNotification object:nil];
    }
    return self;
}

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor whiteColor];
    _table = [[UITableView alloc] initWithFrame:self.view.bounds style:UITableViewStylePlain];
    _table.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _table.dataSource = self;
    _table.delegate = self;
    _table.separatorStyle = UITableViewCellSeparatorStyleNone;
    _table.rowHeight = 79;
    [self.view addSubview:_table];
    _note = [[UILabel alloc] initWithFrame:CGRectInset(self.view.bounds, 20, 60)];
    _note.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _note.numberOfLines = 0;
    _note.textAlignment = NSTextAlignmentCenter;
    _note.textColor = [UIColor grayColor];
    _note.backgroundColor = [UIColor clearColor];
    _note.hidden = YES;
    [self.view addSubview:_note];
    self.navigationItem.leftBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"alert.cancel", nil)
                                                style:UIBarButtonItemStyleBordered target:self action:@selector(cancelTapped)];
    self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"album.next", nil)
                                                 style:UIBarButtonItemStyleDone target:self action:@selector(nextTapped)];
    [self load];
}

- (void)viewWillAppear:(BOOL)animated
{
    [super viewWillAppear:animated];
    [self refresh];
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

- (void)show:(NSString *)note
{
    _note.text = note;
    _note.hidden = NO;
}

/* The camera roll, then what was synced from a computer. Both newest first. */
- (void)load
{
    __weak TGLAlbumPickerViewController *weak = self;
    ALAssetsFilter *filter = _videos ? [ALAssetsFilter allAssets] : [ALAssetsFilter allPhotos];
    NSMutableArray *roll = [NSMutableArray array], *synced = [NSMutableArray array];
    if (_loaded) { [self refresh]; return; }
    _library = [[ALAssetsLibrary alloc] init];
    [_library enumerateGroupsWithTypes:ALAssetsGroupSavedPhotos | ALAssetsGroupLibrary usingBlock:^(ALAssetsGroup *g, BOOL *stop) {
        TGLAlbumPickerViewController *s = weak;
        NSMutableArray *to;
        if (!s) { *stop = YES; return; }
        if (!g) {                                                 /* the end of the enumeration */
            [s->_assets setArray:roll];
            [s->_assets addObjectsFromArray:synced];
            s->_loaded = YES;
            [s refresh];
            if (![s->_assets count]) [s show:NSLocalizedString(@"album.empty", nil)];
            return;
        }
        to = [[g valueForProperty:ALAssetsGroupPropertyType] unsignedIntegerValue] == ALAssetsGroupSavedPhotos ? roll : synced;
        [g setAssetsFilter:filter];
        [g enumerateAssetsWithOptions:NSEnumerationReverse usingBlock:^(ALAsset *a, NSUInteger i, BOOL *st) {
            if (a && [a valueForProperty:ALAssetPropertyAssetURL]) [to addObject:a];
        }];
    } failureBlock:^(NSError *e) {
        [weak show:NSLocalizedString(@"chat.photo.denied.library", nil)];
    }];
}

- (void)refresh
{
    self.navigationItem.rightBarButtonItem.enabled = [_chosen count] > 0;
    self.title = [_chosen count] ? [NSString stringWithFormat:@"%lu / %d", (unsigned long)[_chosen count], TGL_ALBUM_MAX]
                                 : NSLocalizedString(@"album.title", nil);
    [_table reloadData];
}

- (void)cancelTapped
{
    void (^done)(NSArray *, NSString *) = _onDone;
    _onDone = nil;
    if (done) done(nil, nil);
}

- (void)nextTapped
{
    if ([_chosen count])
        [self.navigationController pushViewController:[[TGLAlbumReviewViewController alloc] initWithAssets:_chosen picker:self] animated:YES];
}

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s
{
    _perRow = MAX(1, (NSInteger)(tv.bounds.size.width / 79));
    return ((NSInteger)[_assets count] + _perRow - 1) / _perRow;
}

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    UITableViewCell *cell = [tv dequeueReusableCellWithIdentifier:@"tiles"];
    CGFloat side = floor((tv.bounds.size.width - 4 * (_perRow + 1)) / _perRow);
    NSInteger k;
    if (!cell) {
        cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"tiles"];
        cell.selectionStyle = UITableViewCellSelectionStyleNone;
    }
    for (UIView *v in [cell.contentView.subviews copy]) [v removeFromSuperview];
    for (k = 0; k < _perRow; k++) {
        NSUInteger at = (NSUInteger)(ip.row * _perRow + k), order;
        ALAsset *a;
        UIButton *b;
        UILabel *l;
        if (at >= [_assets count]) break;
        a = [_assets objectAtIndex:at];
        b = [UIButton buttonWithType:UIButtonTypeCustom];
        b.frame = CGRectMake(4 + k * (side + 4), 2, side, MIN(side, 75));
        b.tag = TGL_TILES_TAG + (NSInteger)at;
        [b setImage:[UIImage imageWithCGImage:[a thumbnail]] forState:UIControlStateNormal];
        b.imageView.contentMode = UIViewContentModeScaleAspectFill;
        [b addTarget:self action:@selector(tileTapped:) forControlEvents:UIControlEventTouchUpInside];
        order = [_chosen indexOfObjectIdenticalTo:a];
        if (TGLIsVideo(a)) {
            l = [[UILabel alloc] initWithFrame:CGRectMake(0, b.bounds.size.height - 16, side, 16)];
            l.text = TGLDuration(a);
            l.font = [UIFont boldSystemFontOfSize:12];
            l.textColor = [UIColor whiteColor];
            l.textAlignment = NSTextAlignmentRight;
            l.backgroundColor = [UIColor colorWithWhite:0 alpha:0.45];
            [b addSubview:l];
        }
        if (order != NSNotFound) {
            l = [[UILabel alloc] initWithFrame:CGRectMake(side - 26, 3, 23, 23)];
            l.text = [NSString stringWithFormat:@"%lu", (unsigned long)order + 1];
            l.font = [UIFont boldSystemFontOfSize:13];
            l.textColor = [UIColor whiteColor];
            l.textAlignment = NSTextAlignmentCenter;
            l.backgroundColor = [UIColor clearColor];
            l.layer.backgroundColor = [UIColor colorWithRed:0.20 green:0.53 blue:0.84 alpha:1].CGColor;
            l.layer.cornerRadius = 11.5;
            l.layer.borderWidth = 1.5;
            l.layer.borderColor = [UIColor whiteColor].CGColor;
            [b addSubview:l];
        }
        b.accessibilityLabel = [NSString stringWithFormat:TGLIsVideo(a) ? NSLocalizedString(@"album.item.video", nil) : NSLocalizedString(@"album.item.photo", nil),
                                (long)at + 1];
        if (order != NSNotFound) b.accessibilityTraits |= UIAccessibilityTraitSelected;
        [cell.contentView addSubview:b];
    }
    return cell;
}

- (void)tileTapped:(UIButton *)b
{
    NSUInteger at = (NSUInteger)(b.tag - TGL_TILES_TAG), order;
    ALAsset *a;
    if (at >= [_assets count]) return;
    a = [_assets objectAtIndex:at];
    order = [_chosen indexOfObjectIdenticalTo:a];
    if (order != NSNotFound) [_chosen removeObjectAtIndex:order];
    else if ([_chosen count] < TGL_ALBUM_MAX) [_chosen addObject:a];
    else {
        [[[UIAlertView alloc] initWithTitle:NSLocalizedString(@"app.name", nil) message:NSLocalizedString(@"album.limit", nil)
                                   delegate:nil cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil] show];
        return;
    }
    [self refresh];
}

@end
