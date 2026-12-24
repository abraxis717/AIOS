// QT_STYLE_OVERRIDE=aios gives any Qt 6 Widgets application the look of the desktop.
#include "style.h"
#include <QIcon>
#include <QStylePlugin>
class Plugin : public QStylePlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID QStyleFactoryInterface_iid FILE "plugin.json")
public:
    QStyle *create(const QString &key) override {
        if (key.toLower() != "aios") return nullptr;
        // Programs that name icons without bringing them get plain ones, if installed.
        if (QIcon::fallbackThemeName().isEmpty()) QIcon::setFallbackThemeName("AdwaitaLegacy");
        return new aios::Style;
    }
};
#include "plugin.moc"
