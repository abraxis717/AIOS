// QT_STYLE_OVERRIDE=aios gives any Qt 6 Widgets application the look of the desktop.
#include "style.h"
#include <QStylePlugin>
class Plugin : public QStylePlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID QStyleFactoryInterface_iid FILE "plugin.json")
public:
    QStyle *create(const QString &key) override { return key.toLower() == "aios" ? new aios::Style : nullptr; }
};
#include "plugin.moc"
