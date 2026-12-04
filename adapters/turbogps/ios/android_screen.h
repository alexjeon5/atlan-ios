// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#import <UIKit/UIKit.h>
#include <cstdint>

namespace atlan::turbogps { class Package; }

// An Android app screen drawn with UIKit from the app's own package: its layouts are inflated and laid out as on the
// device (shell/android_layout.hpp) in its 800 x 480 dp window, which is scaled to fit this view. Views are addressed
// by their resource ids, as the app's code does with findViewById. Main thread only.
@interface AndroidScreen : UIView
- (instancetype)initWithPackage:(const atlan::turbogps::Package*)package;
// The window size in dp (the units' screens: 800 x 480).
@property(nonatomic) CGSize windowSize;
// Custom view classes and the layout each inflates into itself (e.g. a top bar class -> "layout/top_bar").
@property(nonatomic, copy) NSDictionary<NSString*, NSString*>* customLayouts;
// Sets the window's content (Activity.setContentView). Returns NO when the layout is missing.
- (BOOL)setContentLayout:(NSString*)layout;
// Adds a layout as the last child of a container view (FragmentTransaction.add). Returns NO when either is missing.
- (BOOL)addLayout:(NSString*)layout toView:(std::uint32_t)containerId;
// Resource id of "type/name", 0 when missing.
- (std::uint32_t)resourceId:(NSString*)typeAndName;
- (BOOL)hasView:(std::uint32_t)viewId;

// View.setVisibility (0 visible, 4 invisible, 8 gone) and getVisibility.
- (void)setVisibility:(int)visibility ofView:(std::uint32_t)viewId;
- (int)visibilityOfView:(std::uint32_t)viewId;
// ImageView.setImageResource / setImageBitmap, View.setBackgroundResource (0 clears).
- (void)setImageResource:(std::uint32_t)resourceId ofView:(std::uint32_t)viewId;
- (void)setImage:(UIImage*)image ofView:(std::uint32_t)viewId;
- (void)setBackgroundResource:(std::uint32_t)resourceId ofView:(std::uint32_t)viewId;
// AnimationDrawable.start/stop on the view's background (or its image when that is the animation).
- (void)startAnimationOfView:(std::uint32_t)viewId;
- (void)stopAnimationOfView:(std::uint32_t)viewId;
// ImageView.setImageMatrix with a rotation about the view's centre, in degrees clockwise.
- (void)setImageRotation:(CGFloat)degrees ofView:(std::uint32_t)viewId;
// TextView.setText.
- (void)setText:(NSString*)text ofView:(std::uint32_t)viewId;
// View.setEnabled / setAlpha.
- (void)setEnabled:(BOOL)enabled ofView:(std::uint32_t)viewId;
- (void)setAlpha:(CGFloat)alpha ofView:(std::uint32_t)viewId;
// View.setOnClickListener; nil removes it.
- (void)setOnClick:(void (^)(void))action ofView:(std::uint32_t)viewId;
// A text attribute's value as the layout file gives it (e.g. a custom view's own attribute); nil when absent.
- (NSString*)attribute:(NSString*)name ofView:(std::uint32_t)viewId;
- (NSInteger)integerAttribute:(NSString*)name ofView:(std::uint32_t)viewId fallback:(NSInteger)fallback;
@end
