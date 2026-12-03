// SPDX-License-Identifier: GPL-2.0-or-later
#import "android_screen.h"
#include "adapters/turbogps/turbogps_package.hpp"
#include "shell/android_inflate.hpp"
#include <cmath>
#include <map>
#include <memory>
#include <string>

using namespace atlan::shell::android;
using LayoutSize = atlan::shell::android::Size;  // MacTypes has a Size too
using atlan::turbogps::Drawable;

namespace {
constexpr std::uint32_t framework_white = 0x0106000b, framework_black = 0x0106000c, framework_transparent = 0x0106000d;

UIColor* colour(std::uint32_t argb) {
    return [UIColor colorWithRed:((argb >> 16) & 255) / 255.0 green:((argb >> 8) & 255) / 255.0 blue:(argb & 255) / 255.0
                           alpha:((argb >> 24) & 255) / 255.0];
}

bool matches(int wanted, bool actual) { return wanted < 0 || (wanted == 1) == actual; }

// The drawable a selector shows in a state (StateListDrawable: the first item whose states all match), down to a
// bitmap, colour or animation.
const Drawable* pick(const Drawable* drawable, bool pressed, bool enabled, int depth = 0) {
    if (!drawable || depth > 8) return nullptr;
    if (drawable->kind != Drawable::Kind::selector) return drawable;
    for (const auto& state : drawable->states) {
        if (matches(state.pressed, pressed) && matches(state.enabled, enabled) && matches(state.selected, false) &&
            matches(state.checked, false) && matches(state.focused, false))
            return pick(state.drawable.get(), pressed, enabled, depth + 1);
    }
    return nullptr;
}

UIViewContentMode content_mode(NSInteger scale_type) {
    switch (scale_type) {
    case 0: return UIViewContentModeTopLeft;       // matrix
    case 1: return UIViewContentModeScaleToFill;   // fitXY
    case 2: return UIViewContentModeScaleAspectFit; // fitStart
    case 4: return UIViewContentModeScaleAspectFit; // fitEnd
    case 5: return UIViewContentModeCenter;        // center
    case 6: return UIViewContentModeScaleAspectFill; // centerCrop
    default: return UIViewContentModeScaleAspectFit; // fitCenter (the default), centerInside
    }
}
}

@class AndroidNodeView;
@interface AndroidScreen ()
- (UIImage*)imageFor:(const Drawable*)drawable;
- (void)needsAndroidLayout;
@end

// One Android view: its background and image (each a drawable that may be a selector or an animation), its text,
// and its click handling.
@interface AndroidNodeView : UIView
@property(nonatomic) BOOL clickable;
@property(nonatomic) BOOL androidEnabled;
@property(nonatomic, copy) void (^click)(void);
@property(nonatomic, weak) AndroidScreen* screen;
@property(nonatomic, readonly) UIImageView* backgroundView;  // created on first use
@property(nonatomic, readonly) UIImageView* imageView;
@property(nonatomic, readonly) UILabel* label;
- (void)refresh;
- (CGSize)contentSizeForWidth:(CGFloat)maxWidth;
@end

@implementation AndroidNodeView {
@public
    std::shared_ptr<const Drawable> _background, _image;
    UIImage* _bitmap;  // setImageBitmap
    UIImageView* _backgroundView;
    UIImageView* _imageView;
    UILabel* _label;
    BOOL _pressed;
    CGFloat _rotation;
    UIViewContentMode _mode;
}

- (instancetype)initWithFrame:(CGRect)frame {
    if ((self = [super initWithFrame:frame])) {
        _androidEnabled = YES;
        _mode = UIViewContentModeScaleAspectFit;
        self.clipsToBounds = NO;
    }
    return self;
}

- (UIImageView*)backgroundView {
    if (!_backgroundView) {
        _backgroundView = [[UIImageView alloc] initWithFrame:self.bounds];
        _backgroundView.contentMode = UIViewContentModeScaleToFill;
        _backgroundView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        [self insertSubview:_backgroundView atIndex:0];
    }
    return _backgroundView;
}

- (UIImageView*)imageView {
    if (!_imageView) {
        _imageView = [[UIImageView alloc] initWithFrame:self.bounds];
        UIView* above = _backgroundView;
        if (above) [self insertSubview:_imageView aboveSubview:above];
        else [self insertSubview:_imageView atIndex:0];
    }
    return _imageView;
}

- (UILabel*)label {
    if (!_label) {
        _label = [[UILabel alloc] initWithFrame:self.bounds];
        _label.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        _label.textColor = UIColor.blackColor;
        _label.numberOfLines = 0;
        [self addSubview:_label];
    }
    return _label;
}

// Shows a drawable (already picked for the state) in an image view: a bitmap, an animation's frames or a colour.
- (void)show:(const Drawable*)drawable in:(UIImageView*)view {
    view.animationImages = nil;
    view.backgroundColor = nil;
    view.image = nil;
    if (!drawable) return;
    switch (drawable->kind) {
    case Drawable::Kind::bitmap: view.image = [_screen imageFor:drawable]; break;
    case Drawable::Kind::color: view.backgroundColor = colour(drawable->argb); break;
    case Drawable::Kind::animation: {
        NSMutableArray<UIImage*>* frames = [NSMutableArray array];
        double total = 0;
        for (const auto& frame : drawable->frames) {
            const Drawable* shown = pick(frame.drawable.get(), NO, YES);
            if (UIImage* image = shown && shown->kind == Drawable::Kind::bitmap ? [_screen imageFor:shown] : nil) {
                // Frames of different lengths: a frame is repeated in 10 ms steps so each keeps its own length.
                const int steps = std::max(1, frame.duration_ms / 10);
                for (int i = 0; i < steps; ++i) [frames addObject:image];
                total += frame.duration_ms / 1000.0;
            }
        }
        if (frames.count) {
            view.image = frames.firstObject;
            view.animationImages = frames;
            view.animationDuration = total > 0 ? total : 0.1 * frames.count;
            view.animationRepeatCount = drawable->oneshot ? 1 : 0;
        }
        break;
    }
    default: break;
    }
}

- (void)refresh {
    const BOOL pressed = _pressed, enabled = _androidEnabled;
    if (_background || _backgroundView) {
        const BOOL animating = _backgroundView.isAnimating;
        [self show:pick(_background.get(), pressed, enabled) in:self.backgroundView];
        if (animating) [_backgroundView startAnimating];
    }
    if (_bitmap) {
        self.imageView.image = _bitmap;
        _imageView.animationImages = nil;
    } else if (_image || _imageView) {
        const BOOL animating = _imageView.isAnimating;
        [self show:pick(_image.get(), pressed, enabled) in:self.imageView];
        if (animating) [_imageView startAnimating];
    }
    _imageView.contentMode = _mode;
}

- (CGSize)intrinsicImageSize:(const Drawable*)drawable {
    const Drawable* shown = pick(drawable, NO, YES);
    if (shown && shown->kind == Drawable::Kind::animation && !shown->frames.empty()) shown = pick(shown->frames.front().drawable.get(), NO, YES);
    if (!shown || shown->kind != Drawable::Kind::bitmap) return CGSizeZero;
    return [_screen imageFor:shown].size;  // points = dp: the image's scale is its density / 160
}

// The content size Android measures for this view (an ImageView's picture, a TextView's text, else its background).
- (CGSize)contentSizeForWidth:(CGFloat)maxWidth {
    if (_label) {
        const CGRect r = [_label.text ?: @"" boundingRectWithSize:CGSizeMake(maxWidth, CGFLOAT_MAX)
                                                          options:NSStringDrawingUsesLineFragmentOrigin
                                                       attributes:@{NSFontAttributeName: _label.font} context:nil];
        return CGSizeMake(std::ceil(r.size.width), std::ceil(r.size.height));
    }
    if (_bitmap) return _bitmap.size;
    if (_image) return [self intrinsicImageSize:_image.get()];
    if (_background) return [self intrinsicImageSize:_background.get()];
    return CGSizeZero;
}

- (void)layoutSubviews {
    [super layoutSubviews];
    if (_imageView) {
        _imageView.transform = CGAffineTransformIdentity;
        _imageView.frame = self.bounds;
        _imageView.transform = CGAffineTransformMakeRotation(_rotation * M_PI / 180.0);
    }
}

- (UIView*)hitTest:(CGPoint)point withEvent:(UIEvent*)event {
    UIView* hit = [super hitTest:point withEvent:event];
    if (hit == self && !(_clickable && _androidEnabled)) return nil;  // touches go to the clickable view below
    return hit;
}

- (void)setPressedState:(BOOL)pressed {
    if (_pressed == pressed) return;
    _pressed = pressed;
    [self refresh];
}
- (void)touchesBegan:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    (void)event;
    (void)touches;
    [self setPressedState:YES];
}
- (void)touchesMoved:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    (void)event;
    [self setPressedState:CGRectContainsPoint(self.bounds, [touches.anyObject locationInView:self])];
}
- (void)touchesEnded:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    (void)event;
    const BOOL inside = CGRectContainsPoint(self.bounds, [touches.anyObject locationInView:self]);
    [self setPressedState:NO];
    if (inside && _click) _click();
}
- (void)touchesCancelled:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    (void)event;
    (void)touches;
    [self setPressedState:NO];
}
@end

namespace {
struct Holder {
    AndroidNodeView* __strong view;
};
AndroidNodeView* node_of(const View& view) {
    return view.user ? static_cast<Holder*>(view.user.get())->view : nil;
}
}

@implementation AndroidScreen {
    const atlan::turbogps::Package* _package;
    std::unique_ptr<View> _root;
    std::map<const Drawable*, UIImage*> _images;
    std::map<std::uint32_t, std::map<std::string, std::string>> _texts;      // attributes kept per view id
    std::map<std::uint32_t, std::map<std::string, std::uint32_t>> _numbers;
    UIView* _canvas;
    BOOL _dirty;
}

- (instancetype)initWithPackage:(const atlan::turbogps::Package*)package {
    if ((self = [super initWithFrame:CGRectZero])) {
        _package = package;
        _windowSize = CGSizeMake(800, 480);
        self.backgroundColor = UIColor.blackColor;
        _canvas = [[UIView alloc] initWithFrame:CGRectMake(0, 0, _windowSize.width, _windowSize.height)];
        _canvas.clipsToBounds = YES;
        [self addSubview:_canvas];
    }
    return self;
}

- (UIImage*)imageFor:(const Drawable*)drawable {
    if (!drawable || drawable->kind != Drawable::Kind::bitmap) return nil;
    if (const auto found = _images.find(drawable); found != _images.end()) return found->second;
    NSData* data = [NSData dataWithBytes:drawable->image.data() length:drawable->image.size()];
    UIImage* image = [UIImage imageWithData:data scale:drawable->density / 160.0];
    _images[drawable] = image;
    return image;
}

- (std::uint32_t)resourceId:(NSString*)typeAndName {
    return _package->id(typeAndName.UTF8String);
}

- (void)needsAndroidLayout {
    _dirty = YES;
    [self setNeedsLayout];
}

// Builds the view tree of a layout file and the UIKit views that draw it.
- (std::unique_ptr<View>)inflateLayout:(NSString*)layout {
    std::unique_ptr<View> root;
    try {
        const XmlElement element = _package->xml(layout.UTF8String);
        __weak AndroidScreen* weakSelf = self;
        Decorate decorate = [weakSelf](View& view, const XmlElement& e) {
            AndroidScreen* strongSelf = weakSelf;
            if (strongSelf) [strongSelf decorate:view element:e];
        };
        root = inflate(element, _package->resources(), _package->device(), decorate);
    } catch (const std::exception&) {
        return nullptr;
    }
    return root;
}

- (void)decorate:(View&)view element:(const XmlElement&)element {
    const auto& resources = _package->resources();
    const auto& device = _package->device();
    // A custom view inflates its own layout into itself.
    NSString* kind = [NSString stringWithUTF8String:view.kind.c_str()];
    if (NSString* custom = _customLayouts[kind]) {
        if (auto inner = [self inflateLayout:custom]) {
            view.children.clear();
            view.children.push_back(std::move(inner));
        }
    }
    AndroidNodeView* node = [[AndroidNodeView alloc] initWithFrame:CGRectZero];
    node.screen = self;
    view.user = std::shared_ptr<void>(new Holder{node}, [](void* p) { delete static_cast<Holder*>(p); });
    // Attributes the app's code may ask for later (its custom views read their own ones).
    if (view.id) {
        for (const auto& a : element.attributes) {
            if (!a.raw.empty()) _texts[view.id][a.name] = a.raw;
            else if (a.value.type == ValueType::string) _texts[view.id][a.name] = a.value.string;
            if (a.value.is_int()) _numbers[view.id][a.name] = a.value.data;
        }
    }
    if (const auto* background = element.attribute("background")) {
        if (background->value.type == ValueType::reference && background->value.data == framework_transparent) {
        } else if (background->value.type == ValueType::reference || background->value.is_color()) {
            node->_background = _package->drawable(background->value);
        }
    }
    const bool image_view = view.kind == "ImageView" || view.kind == "ImageButton";
    if (image_view) {
        if (const auto* src = element.attribute("src")) node->_image = _package->drawable(src->value);
        node->_mode = content_mode(static_cast<NSInteger>(integer(element, "scaleType", resources, device, 3)));
    }
    const bool button = view.kind == "Button" || view.kind == "ImageButton" || view.kind == "CheckBox";
    node.clickable = button || integer(element, "clickable", resources, device, 0) != 0;
    if (const auto* enabled = element.attribute("enabled")) node.androidEnabled = enabled->value.data != 0;
    if (const auto* alpha = element.attribute("alpha"); alpha && alpha->value.type == ValueType::floating) node.alpha = floating(alpha->value.data);
    const bool text_view = view.kind == "TextView" || view.kind == "TextClock" || view.kind == "EditText" || view.kind == "Button";
    if (text_view && (view.kind != "Button" || element.attribute("text"))) {
        UILabel* label = node.label;
        if (const auto* text = element.attribute("text")) label.text = [NSString stringWithUTF8String:_package->text(text->value).c_str()];
        const float size = dimension_dp(element, "textSize", resources, device, 14);
        const bool bold = (integer(element, "textStyle", resources, device, 0) & 1) != 0;
        label.font = bold ? [UIFont boldSystemFontOfSize:size] : [UIFont systemFontOfSize:size];
        if (const auto* color = element.attribute("textColor")) {
            Value value = resources.resolve(color->value, device);
            if (value.type == ValueType::reference && value.data == framework_white) label.textColor = UIColor.whiteColor;
            else if (value.type == ValueType::reference && value.data == framework_black) label.textColor = UIColor.blackColor;
            else if (value.is_color()) label.textColor = colour(argb(value));
        }
        const int g = view.gravity;
        label.textAlignment = (g & gravity::horizontal_mask) == gravity::center_horizontal ? NSTextAlignmentCenter
                            : (g & gravity::horizontal_mask) == gravity::right            ? NSTextAlignmentRight
                                                                                          : NSTextAlignmentLeft;
        if (integer(element, "maxLines", resources, device, 0) == 1 || integer(element, "singleLine", resources, device, 0) != 0) {
            label.numberOfLines = 1;
            label.lineBreakMode = NSLineBreakByTruncatingTail;
        }
    }
    if (view.container == Container::none) {
        __weak AndroidNodeView* weakNode = node;
        view.content = [weakNode](float max_width) -> LayoutSize {
            AndroidNodeView* n = weakNode;
            if (!n) return {};
            const CGSize s = [n contentSizeForWidth:max_width];
            return {static_cast<float>(s.width), static_cast<float>(s.height)};
        };
    }
    [node refresh];
}

// Adds the UIKit views of a view tree under `parent`.
- (void)attach:(View&)view to:(UIView*)parent {
    AndroidNodeView* node = node_of(view);
    if (!node) return;
    [parent addSubview:node];
    for (auto& child : view.children) [self attach:*child to:node];
    if (node->_label) [node bringSubviewToFront:node->_label];
}

- (BOOL)setContentLayout:(NSString*)layout {
    auto root = [self inflateLayout:layout];
    if (!root) return NO;
    for (UIView* old in _canvas.subviews.copy) [old removeFromSuperview];
    _root = std::move(root);
    [self attach:*_root to:_canvas];
    [self needsAndroidLayout];
    return YES;
}

- (BOOL)addLayout:(NSString*)layout toView:(std::uint32_t)containerId {
    View* container = _root ? find(*_root, containerId) : nullptr;
    if (!container) return NO;
    auto child = [self inflateLayout:layout];
    if (!child) return NO;
    View& added = *child;
    container->children.push_back(std::move(child));
    [self attach:added to:node_of(*container)];
    [self needsAndroidLayout];
    return YES;
}

- (View*)view:(std::uint32_t)viewId {
    return _root && viewId ? find(*_root, viewId) : nullptr;
}

- (BOOL)hasView:(std::uint32_t)viewId { return [self view:viewId] != nullptr; }

- (void)apply:(View&)view {
    AndroidNodeView* node = node_of(view);
    if (node) {
        node.frame = CGRectMake(view.frame.x, view.frame.y, view.frame.width, view.frame.height);
        node.hidden = view.visibility != Visibility::visible;
    }
    for (auto& child : view.children) [self apply:*child];
}

- (void)layoutSubviews {
    [super layoutSubviews];
    if (_root && _dirty) {
        _dirty = NO;
        layout(*_root, static_cast<float>(_windowSize.width), static_cast<float>(_windowSize.height));
        [self apply:*_root];
    }
    // The window is scaled to fit this view, centred.
    const CGSize size = self.bounds.size;
    const CGFloat scale = std::min(size.width / _windowSize.width, size.height / _windowSize.height);
    _canvas.transform = CGAffineTransformIdentity;
    _canvas.bounds = CGRectMake(0, 0, _windowSize.width, _windowSize.height);
    _canvas.center = CGPointMake(size.width / 2, size.height / 2);
    _canvas.transform = CGAffineTransformMakeScale(scale, scale);
}

- (void)setVisibility:(int)visibility ofView:(std::uint32_t)viewId {
    View* view = [self view:viewId];
    if (!view) return;
    const Visibility v = visibility == 8 ? Visibility::gone : visibility == 4 ? Visibility::invisible : Visibility::visible;
    if (view->visibility == v) return;
    view->visibility = v;
    [self needsAndroidLayout];
}

- (int)visibilityOfView:(std::uint32_t)viewId {
    View* view = [self view:viewId];
    if (!view) return 8;
    return view->visibility == Visibility::gone ? 8 : view->visibility == Visibility::invisible ? 4 : 0;
}

- (void)setImageResource:(std::uint32_t)resourceId ofView:(std::uint32_t)viewId {
    View* view = [self view:viewId];
    AndroidNodeView* node = view ? node_of(*view) : nil;
    if (!node) return;
    node->_bitmap = nil;
    node->_image = _package->drawable(resourceId);
    [node refresh];
    [self needsAndroidLayout];
}

- (void)setImage:(UIImage*)image ofView:(std::uint32_t)viewId {
    View* view = [self view:viewId];
    AndroidNodeView* node = view ? node_of(*view) : nil;
    if (!node) return;
    node->_bitmap = image;
    node->_image = nullptr;
    [node refresh];
    [self needsAndroidLayout];
}

- (void)setBackgroundResource:(std::uint32_t)resourceId ofView:(std::uint32_t)viewId {
    View* view = [self view:viewId];
    AndroidNodeView* node = view ? node_of(*view) : nil;
    if (!node) return;
    [node->_backgroundView stopAnimating];
    node->_background = resourceId ? _package->drawable(resourceId) : nullptr;
    [node refresh];
    [self needsAndroidLayout];
}

- (void)startAnimationOfView:(std::uint32_t)viewId {
    View* view = [self view:viewId];
    AndroidNodeView* node = view ? node_of(*view) : nil;
    if (!node) return;
    if (node->_backgroundView.animationImages.count) [node->_backgroundView startAnimating];
    else if (node->_imageView.animationImages.count) [node->_imageView startAnimating];
}

- (void)stopAnimationOfView:(std::uint32_t)viewId {
    View* view = [self view:viewId];
    AndroidNodeView* node = view ? node_of(*view) : nil;
    if (!node) return;
    [node->_backgroundView stopAnimating];
    [node->_imageView stopAnimating];
}

- (void)setImageRotation:(CGFloat)degrees ofView:(std::uint32_t)viewId {
    View* view = [self view:viewId];
    AndroidNodeView* node = view ? node_of(*view) : nil;
    if (!node) return;
    node->_rotation = degrees;
    (void)node.imageView;
    [node setNeedsLayout];
}

- (void)setText:(NSString*)text ofView:(std::uint32_t)viewId {
    View* view = [self view:viewId];
    AndroidNodeView* node = view ? node_of(*view) : nil;
    if (!node) return;
    node.label.text = text;
    if (view->width == View::wrap_content || view->height == View::wrap_content) [self needsAndroidLayout];
}

- (void)setEnabled:(BOOL)enabled ofView:(std::uint32_t)viewId {
    View* view = [self view:viewId];
    AndroidNodeView* node = view ? node_of(*view) : nil;
    node.androidEnabled = enabled;
    [node refresh];
}

- (void)setAlpha:(CGFloat)alpha ofView:(std::uint32_t)viewId {
    View* view = [self view:viewId];
    if (AndroidNodeView* node = view ? node_of(*view) : nil) node.alpha = alpha;
}

- (void)setOnClick:(void (^)(void))action ofView:(std::uint32_t)viewId {
    View* view = [self view:viewId];
    AndroidNodeView* node = view ? node_of(*view) : nil;
    if (!node) return;
    node.click = action;
    if (action) node.clickable = YES;
}

- (NSString*)attribute:(NSString*)name ofView:(std::uint32_t)viewId {
    const auto view = _texts.find(viewId);
    if (view == _texts.end()) return nil;
    const auto found = view->second.find(name.UTF8String);
    return found == view->second.end() ? nil : [NSString stringWithUTF8String:found->second.c_str()];
}

- (NSInteger)integerAttribute:(NSString*)name ofView:(std::uint32_t)viewId fallback:(NSInteger)fallback {
    const auto view = _numbers.find(viewId);
    if (view == _numbers.end()) return fallback;
    const auto found = view->second.find(name.UTF8String);
    return found == view->second.end() ? fallback : static_cast<NSInteger>(static_cast<std::int32_t>(found->second));
}
@end
