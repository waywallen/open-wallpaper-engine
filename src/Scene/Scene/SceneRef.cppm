export module wescene.scene_ref;
import rstd;

export namespace owe
{
// Loading transfers the graph to the render thread. Only the scene owner edits it.
// References held by snapshots may outlive the graph, so lifetime is counted atomically.
template<typename T>
class SceneRef : public rstd::DefaultInClass<SceneRef<T>, rstd::clone::Clone> {
    struct Object {
        template<typename... Args>
        explicit Object(Args&&... args): value(rstd::forward<Args>(args)...) {}
        mutable T value;
    };
    using Owner = rstd::sync::Arc<Object>;
    Owner object_;
    explicit SceneRef(Owner object): object_(rstd::move(object)) {}

public:
    class Weak {
        rstd::sync::Weak<Object> weak_;
        friend class SceneRef;
        explicit Weak(rstd::sync::Weak<Object> weak): weak_(rstd::move(weak)) {}

    public:
        Weak(): weak_(rstd::sync::Weak<Object>::make()) {}
        auto upgrade() const -> SceneRef { return SceneRef(weak_.upgrade()); }
        bool expired() const { return weak_.expired(); }
    };

    template<typename... Args>
    static auto make(Args&&... args) -> SceneRef {
        return SceneRef(Owner::make(rstd::forward<Args>(args)...));
    }
    auto        clone() const -> SceneRef { return SceneRef(object_.clone()); }
    auto        downgrade() const -> Weak { return Weak(object_.downgrade()); }
    static bool ptr_eq(const SceneRef& a, const SceneRef& b) {
        return Owner::ptr_eq(a.object_, b.object_);
    }
    explicit operator bool() const { return bool(object_); }
    auto     as_ptr() const -> rstd::mut_ptr<T> {
        return rstd::mut_ptr<T>::from_raw_parts(operator->());
    }
    auto operator->() const -> T* { return &object_->value; }
    auto operator*() const -> T& { return object_->value; }
    auto deref() const -> rstd::ref<T> { return rstd::ref<T>::from_raw_parts(operator->()); }
    auto deref_mut() const -> rstd::mut_ref<T> {
        return rstd::mut_ref<T>::from_raw_parts(operator->());
    }
};
} // namespace owe
