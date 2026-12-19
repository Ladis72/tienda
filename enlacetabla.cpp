#include "enlacetabla.h"

#include "articulos.h"
#include "clientes.h"
#include "configuracion.h"
#include "proveedores.h"

extern Configuracion *conf;

#include <QAbstractItemDelegate>
#include <QColor>
#include <QEvent>
#include <QMap>
#include <QMouseEvent>
#include <QObject>
#include <QPalette>
#include <QPointer>
#include <QStyledItemDelegate>
#include <QTableView>
#include <QWidget>
#include <utility>

namespace {

/**
 * @brief Delegado visual que pinta el texto como enlace azul subrayado cuando existe un ID válido.
 */
class EnlaceTablaDelegate : public QStyledItemDelegate
{
public:
    EnlaceTablaDelegate(TipoFichaEnlace tipo,
                        std::function<QString(const QModelIndex &)> extractor,
                        QObject *parent = nullptr)
        : QStyledItemDelegate(parent)
        , m_tipo(tipo)
        , m_extractor(std::move(extractor))
    {
    }

protected:
    void initStyleOption(QStyleOptionViewItem *option,
                         const QModelIndex &index) const override
    {
        QStyledItemDelegate::initStyleOption(option, index);
        if (!option || !index.isValid() || option->text.trimmed().isEmpty() || !m_extractor) {
            return;
        }

        const QString id = m_extractor(index).trimmed();
        if (!EnlaceTabla::esIdValido(m_tipo, id)) {
            return;
        }

        // Estilo visual uniforme de enlace acorde al tema claro global
        option->font.setUnderline(true);
        option->palette.setColor(QPalette::Text, QColor("#1565c0"));
    }

private:
    TipoFichaEnlace m_tipo;
    std::function<QString(const QModelIndex &)> m_extractor;
};

/**
 * @brief Controlador por tabla que gestiona el cursor de mano y la apertura de fichas al hacer clic.
 */
class EnlaceTablaController : public QObject
{
public:
    struct ConfigColumna {
        TipoFichaEnlace tipo = TipoFichaEnlace::Articulo;
        std::function<QString(const QModelIndex &)> extractor;
        QPointer<QWidget> parentDialog;
        QPointer<EnlaceTablaDelegate> delegate;
        QAbstractItemDelegate *prevDelegate = nullptr;
    };

    explicit EnlaceTablaController(QTableView *view)
        : QObject(view)
        , m_view(view)
    {
        setObjectName("EnlaceTablaController");
        m_view->setMouseTracking(true);
        if (m_view->viewport()) {
            m_view->viewport()->setMouseTracking(true);
            m_view->viewport()->installEventFilter(this);
        }

        connect(m_view, &QAbstractItemView::clicked, this, [this](const QModelIndex &index) {
            onViewClicked(index);
        });
    }

    void registrarColumna(int colEnlace,
                          TipoFichaEnlace tipo,
                          std::function<QString(const QModelIndex &)> extractor,
                          QWidget *parentDialog,
                          bool instalarDelegado)
    {
        if (!m_view || colEnlace < 0) {
            return;
        }

        // Si ya existía un enlace en esa columna, conservar el delegado original y retirar el previo
        QAbstractItemDelegate *prevDelegate = m_view->itemDelegateForColumn(colEnlace);
        if (m_columnas.contains(colEnlace)) {
            ConfigColumna anterior = m_columnas.take(colEnlace);
            prevDelegate = anterior.prevDelegate;
            if (anterior.delegate) {
                anterior.delegate->deleteLater();
            }
        }

        EnlaceTablaDelegate *delegado = nullptr;
        if (instalarDelegado) {
            delegado = new EnlaceTablaDelegate(tipo, extractor, this);
            m_view->setItemDelegateForColumn(colEnlace, delegado);
        }

        ConfigColumna cfg;
        cfg.tipo = tipo;
        cfg.extractor = std::move(extractor);
        cfg.parentDialog = parentDialog;
        cfg.delegate = delegado;
        cfg.prevDelegate = prevDelegate;
        m_columnas.insert(colEnlace, std::move(cfg));
    }

    void limpiar()
    {
        if (m_view) {
            for (auto it = m_columnas.begin(); it != m_columnas.end(); ++it) {
                const int col = it.key();
                const ConfigColumna &cfg = it.value();
                if (m_view->itemDelegateForColumn(col) == cfg.delegate) {
                    m_view->setItemDelegateForColumn(col, cfg.prevDelegate);
                }
                if (cfg.delegate) {
                    cfg.delegate->deleteLater();
                }
            }
            if (m_view->viewport()) {
                m_view->viewport()->unsetCursor();
            }
        }
        m_columnas.clear();
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (m_view && watched == m_view->viewport()) {
            if (event->type() == QEvent::MouseMove) {
                auto *me = static_cast<QMouseEvent *>(event);
                const QModelIndex idx = m_view->indexAt(me->pos());
                if (indiceEsEnlace(idx)) {
                    m_view->viewport()->setCursor(Qt::PointingHandCursor);
                } else {
                    m_view->viewport()->unsetCursor();
                }
            } else if (event->type() == QEvent::Leave) {
                m_view->viewport()->unsetCursor();
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    bool indiceEsEnlace(const QModelIndex &idx, QString *idOut = nullptr, ConfigColumna *cfgOut = nullptr) const
    {
        if (!idx.isValid() || !m_columnas.contains(idx.column())) {
            return false;
        }
        if (idx.data(Qt::DisplayRole).toString().trimmed().isEmpty()) {
            return false;
        }
        const ConfigColumna &cfg = m_columnas.value(idx.column());
        if (!cfg.extractor) {
            return false;
        }
        const QString id = cfg.extractor(idx).trimmed();
        if (!EnlaceTabla::esIdValido(cfg.tipo, id)) {
            return false;
        }
        if (idOut) {
            *idOut = id;
        }
        if (cfgOut) {
            *cfgOut = cfg;
        }
        return true;
    }

    void onViewClicked(const QModelIndex &index)
    {
        QString id;
        ConfigColumna cfg;
        if (!indiceEsEnlace(index, &id, &cfg)) {
            return;
        }

        QWidget *padre = cfg.parentDialog ? cfg.parentDialog.data()
                                          : (m_view ? m_view->window() : nullptr);
        switch (cfg.tipo) {
        case TipoFichaEnlace::Articulo:
            EnlaceTabla::abrirArticulo(id, padre);
            break;
        case TipoFichaEnlace::Cliente:
            EnlaceTabla::abrirCliente(id, padre);
            break;
        case TipoFichaEnlace::Proveedor:
            EnlaceTabla::abrirProveedor(id, padre);
            break;
        }
    }

    QPointer<QTableView> m_view;
    QMap<int, ConfigColumna> m_columnas;
};

EnlaceTablaController *buscarControlador(QTableView *view)
{
    if (!view) {
        return nullptr;
    }
    for (QObject *hijo : view->children()) {
        if (auto *ctrl = dynamic_cast<EnlaceTablaController *>(hijo)) {
            return ctrl;
        }
    }
    return nullptr;
}

} // namespace

namespace EnlaceTabla {

bool esIdValido(TipoFichaEnlace tipo, const QString &id)
{
    const QString idLimpio = id.trimmed();
    if (idLimpio.isEmpty()) {
        return false;
    }
    if ((tipo == TipoFichaEnlace::Cliente || tipo == TipoFichaEnlace::Proveedor) &&
        idLimpio == QLatin1String("0")) {
        return false;
    }
    return true;
}

void abrirArticulo(const QString &codigo, QWidget *parent)
{
    // Respetar permisos del rol antes de abrir la ficha mediante enlace
    if (!conf || !conf->permisos() || !conf->permisos()->tiene("articulos")) {
        return;
    }
    const QString codLimpio = codigo.trimmed();
    if (codLimpio.isEmpty()) {
        return;
    }
    Articulos *artDlg = new Articulos(parent);
    artDlg->cargarArticuloPorCodigo(codLimpio);
    artDlg->exec();
    delete artDlg;
}

void abrirCliente(const QString &idCliente, QWidget *parent)
{
    // Respetar permisos del rol antes de abrir la ficha mediante enlace
    if (!conf || !conf->permisos() || !conf->permisos()->tiene("clientes")) {
        return;
    }
    const QString idLimpio = idCliente.trimmed();
    if (!esIdValido(TipoFichaEnlace::Cliente, idLimpio)) {
        return;
    }
    Clientes *cliDlg = new Clientes(parent, idLimpio);
    cliDlg->exec();
    delete cliDlg;
}

void abrirProveedor(const QString &idProveedor, QWidget *parent)
{
    // Respetar permisos del rol antes de abrir la ficha mediante enlace
    if (!conf || !conf->permisos() || !conf->permisos()->tiene("proveedores")) {
        return;
    }
    const QString idLimpio = idProveedor.trimmed();
    if (!esIdValido(TipoFichaEnlace::Proveedor, idLimpio)) {
        return;
    }
    Proveedores *provDlg = new Proveedores(parent);
    provDlg->cargarProveedorPorId(idLimpio);
    provDlg->exec();
    delete provDlg;
}

void instalar(QTableView *view,
              int colEnlace,
              TipoFichaEnlace tipo,
              std::function<QString(const QModelIndex &)> extractorId,
              QWidget *parentDialog,
              bool instalarDelegado)
{
    if (!view || colEnlace < 0 || !extractorId) {
        return;
    }

    EnlaceTablaController *controller = buscarControlador(view);
    if (!controller) {
        controller = new EnlaceTablaController(view);
    }
    controller->registrarColumna(colEnlace, tipo, std::move(extractorId), parentDialog, instalarDelegado);
}

void instalar(QTableView *view,
              int colEnlace,
              int colId,
              TipoFichaEnlace tipo,
              QWidget *parentDialog,
              bool instalarDelegado)
{
    instalar(view,
             colEnlace,
             tipo,
             [colId](const QModelIndex &idx) {
                 return idx.siblingAtColumn(colId).data(Qt::DisplayRole).toString().trimmed();
             },
             parentDialog,
             instalarDelegado);
}

void limpiar(QTableView *view)
{
    if (!view) {
        return;
    }
    if (EnlaceTablaController *controller = buscarControlador(view)) {
        controller->limpiar();
    }
}

} // namespace EnlaceTabla
