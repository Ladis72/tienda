#include "caducidades.h"
#include "enlacetabla.h"
#include "ui_caducidades.h"

#include <QHash>
#include <QSqlQuery>
#include <memory>

Caducidades::Caducidades(QWidget *parent)
    : QDialog(parent)
    , ui(new Ui::Caducidades)
{
    ui->setupUi(this);
    modelo = new QSqlRelationalTableModel(this, QSqlDatabase::database(conf->getConexionLocal()));
    modelo->setTable("lotes");
    modelo->setRelation(1, QSqlRelation("articulos", "cod", "descripcion"));
    modelo->setSort(3, Qt::AscendingOrder);
    modelo->select();
    ui->tableView->setModel(modelo);
    ui->tableView->hideColumn(0);
    ui->tableView->resizeColumnsToContents();

    // Caché idLote -> ean para evitar repetir consultas SQL al mover el ratón
    auto cacheEan = std::make_shared<QHash<QString, QString>>();
    EnlaceTabla::instalar(
        ui->tableView,
        1,
        TipoFichaEnlace::Articulo,
        [cacheEan](const QModelIndex &idx) {
            const QString idLote = idx.siblingAtColumn(0).data(Qt::DisplayRole).toString().trimmed();
            if (idLote.isEmpty()) {
                return QString();
            }
            if (cacheEan->contains(idLote)) {
                return cacheEan->value(idLote);
            }
            QString ean;
            QSqlQuery q(QSqlDatabase::database(conf->getConexionLocal()));
            q.prepare("SELECT ean FROM lotes WHERE id = ? LIMIT 1");
            q.bindValue(0, idLote);
            if (q.exec() && q.next()) {
                ean = q.value(0).toString().trimmed();
            }
            cacheEan->insert(idLote, ean);
            return ean;
        },
        this);
}

Caducidades::~Caducidades()
{
    delete ui;
}
